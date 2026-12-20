#!/usr/bin/env python3
"""Option C's build step: arm64 libraries translated for a JVM compiled to wasm, with no one picking files, symbols or
signatures.

    translate.py OUT LIB.so|DIR... [--objects] [--imports FILE]... [--extension FILE.inc]... [--profile FILE]...
                 [--allow-missing] [--no-verify]

Takes every *.so given, or in each DIR. For each library:
  - checks what it needs: its imports against the runtime's (rt/bionic_*.inc, rt/gles.inc, and the names listed in each
    --imports file: what an extension answers, see rt/ecv_rt.cpp) and those of the libraries given with it that it is linked
    with (DT_NEEDED: translated too, and loaded first). A library that needs more, or that needs a refused one, is refused,
    with the reasons, unless --allow-missing (a missing import then stops the program if it is ever called);
  - translates it (lift.sh), entry JNI_OnLoad or its first exported function;
  - verifies it: no armv8.0 instruction that neither the lifter nor the runtime's interpreter (rt/ecv_interp.inc)
    translates, and every distinct data-processing instruction giving arm64's results (nativelib/c/conform, with unkernel
    running the real arm64 code; --no-verify skips it). Only which NaN an operation returns may differ. Results are kept
    per instruction and per lifter in build/nativelib/c/conform-cache;
  - compiles it with emcc, a large library in parts (tools/pieces.cpp, or tools/split.cpp with --objects); JOBS compilers
    at once (default 3).

Default: each library becomes a WebAssembly module (module.sh) that java.wasm (nativelib/jvm/link.sh) loads at
System.loadLibrary: OUT/lib/<library> and <library>.wasm, the folder to have on java.library.path. Every library is
translated at the same link address, so its module depends on its own bytes only: modules are kept in a cache
(NATIVELIB_CACHE, default build/nativelib/c/module-cache) by the library's content, its entry and what translates it
(translator_id()). A library met again is not translated again. Each module records which .so it was made from
(stamp.py); the loader checks it. A module does not embed its library's image: the loader makes it from the .so beside it.

--profile: the functions of each library that run (tools/coverage.py --profile, from a run of a build with ECV_COVERAGE=1):
a library it names becomes two modules (tools/pieces.cpp), <library>.wasm with those functions, loaded with the library,
and <library>.cold.wasm with the rest, loaded at the first call of one of them. A function missing from the profile only
costs that load.

--objects: for a program of one's own instead (test/real.sh): OUT/objects.txt lists each library's object and the runtime's
(built with the --extension files), OUT/link.txt the link's other options.

OUT/report.json and the printed summary say what was translated, refused and why.
"""
import concurrent.futures
import glob
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "../.."))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "rt"))
import eh  # noqa: E402
import stamp  # noqa: E402

LINK0, LINK_STEP = 0x7E5700000000, 0x10000000  # each library gets 256 MB of link space
PART_BYTES = 15 << 20  # a module above this size is compiled in parts (tools/split.cpp)
SYSTEM_LIBS = {"libc.so", "libm.so", "libdl.so", "liblog.so"}  # answered by the runtime's thunks
JNI_INC = os.environ.get("JNI_INC", os.path.join(ROOT, "build/wasm/images/static-jdk/include"))
REMILL_INC = os.path.join(ROOT, "build/nativelib/c/elfconv/backend/remill/include")
CACHE = os.environ.get("NATIVELIB_CACHE", os.path.join(ROOT, "build/nativelib/c/module-cache"))
# What a cached translation keeps of a library's report.
CACHED = ("prefix", "link", "entry", "translate_s", "undecoded", "unreachable", "interpreted", "stack_switches",
          "conformance_known", "conformance_differ", "module_size", "cold_size", "compile_s")


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        raise RuntimeError("%s failed:\n%s%s" % (cmd[0], r.stdout[-3000:], r.stderr[-3000:]))
    return r.stdout


def runtime_imports():
    """The import names the runtime answers (rt/bionic_*.inc): thunks and data symbols."""
    src = "".join(open(os.path.join(HERE, "rt", f)).read() for f in ("bionic_libc.inc", "bionic_posix.inc"))
    names = set(re.findall(r'\b(?:LIBC[EPR]?|VARIADIC)\("([^"]+)"', src))
    names |= set(re.findall(r'data_syms\["([^"]+)"\]', src))
    names |= set(re.findall(r'\bCT\((\w+)\);', src))
    names |= set(re.findall(r'\b(?:NDK|NOT_HERE)\((\w+)\);', src))
    for f in re.findall(r'\bCFG\((\w+)\);', src):
        names |= {"AConfiguration_get" + f, "AConfiguration_set" + f}
    for f in re.findall(r'\bWT\((\w+)\);', src):
        names |= {f, f + "_l"}
    for f in re.findall(r'\bD[12]\((\w+)\);', src):
        names |= {f, f + "f"}
    return names


def gles_imports():
    """The EGL and OpenGL ES functions of rt/gles.inc, which is compiled in for an app that uses them."""
    src = open(os.path.join(HERE, "rt", "gles.inc")).read()
    return set(re.findall(r'\bLIBC\("([^"]+)"', src)) | set(re.findall(r'\bGL1\((\w+)\)', src)) - {"name"}


def uses_gles(path, imports):
    """Whether a library imports EGL or OpenGL ES functions, or names their libraries (to dlopen them)."""
    with open(path, "rb") as f:
        data = f.read()
    return any(re.match(r"(egl|gl)[A-Z]", i) for i in imports) or any(
        b"\0" + x + b"\0" in data for x in (b"libEGL.so", b"libGLESv2.so", b"libGLESv3.so"))


def elf_info(path):
    """NEEDED libraries, defined function exports, undefined imports (name -> weak?), load span, and every
    defined symbol another library can import."""
    needed = re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", run(["readelf", "-dW", path]))
    exports, imports, defined = [], {}, set()
    for line in run(["readelf", "--dyn-syms", "-W", path]).splitlines():
        p = line.split()
        if len(p) < 8 or not p[0].endswith(":"):
            continue
        typ, bind, ndx, name = p[3], p[4], p[6], p[7].split("@")[0]
        if ndx == "UND":
            if name:
                imports[name] = bind == "WEAK"
        elif bind in ("GLOBAL", "WEAK") and typ != "TLS":
            defined.add(name)
            if typ == "FUNC":
                exports.append(name)
    span = 0
    for line in run(["readelf", "-lW", path]).splitlines():
        p = line.split()
        if p[:1] == ["LOAD"]:
            span = max(span, int(p[2], 16) + int(p[5], 16))
    return needed, exports, imports, span, defined


OBJDUMP = os.path.expanduser(os.environ.get(
    "OBJDUMP", "~/Android/Sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objdump"))
QEMU = "build/nativelib/qemu/root/usr/bin/qemu-aarch64"  # the second oracle, if fetch-qemu.sh has run
CLANG = os.path.join(os.path.dirname(OBJDUMP), "clang")


def refuse(r, why):
    r["status"] = "refused"
    r["reasons"] = r.get("reasons", []) + [why]


def decode(words, *flags):
    """{word: instruction} for those of the (hexadecimal) instruction words that are instructions, by llvm-objdump."""
    with tempfile.TemporaryDirectory() as d:
        with open(d + "/w.S", "w") as f:
            f.write(".text\n" + "".join(".inst 0x%s\n" % w for w in sorted(words)))
        run([CLANG, "--target=aarch64-linux-android30", "-c", "-o", d + "/w.o", d + "/w.S"])
        o = run([OBJDUMP, "-d", *flags, d + "/w.o"])
    return {m[1]: " ".join(m[2].split()) for m in re.finditer(r"^\s*[0-9a-f]+:\s+([0-9a-f]{8})\s+(.*)", o, re.M)
            if m[2] != "<unknown>" and not m[2].startswith("udf")}


def in_data(pc, word, valid):
    """Whether the straight run of words around pc, up to a jump or return on each side, has one that is no
    instruction: a table between functions (OpenSSL's assembly), or what follows a call that never returns."""
    for step in (4, -4):
        a = pc + step
        while a in word and not re.match(r"(b|br|ret|retaa|retab)( |$)", valid.get(word[a], "")):
            if word[a] not in valid:
                return True
            a += step
    return False


def undecoded(bc, so):
    """The instructions with neither a lifted translation nor an interpreted one (rt/ecv_interp.inc). Each stops the
    program if it is reached. Returns
      - address -> instruction for those that plain armv8.0 code can reach: the library must be refused;
      - the number of others: data read as code, and instructions of newer CPUs. Those are behind a check of the
        CPU, and the runtime's has no optional feature (AT_HWCAP and the ID registers read 0);
      - the number of interpreted ones."""
    with open(bc + ".untranslated") as f:  # (written by tools/rebias)
        pcs = sorted(set(int(x, 16) for x in f.read().split()))
    if not pcs:
        return {}, 0, 0
    tool, src = (os.path.join(ROOT, "build/nativelib/c/tools/interp_check"), os.path.join(HERE, "rt/interp_check.cpp"))
    inc = os.path.join(HERE, "rt/ecv_interp.inc")
    if not os.path.exists(tool) or os.path.getmtime(tool) < max(os.path.getmtime(src), os.path.getmtime(inc)):
        run(["clang++", "-std=c++20", "-O1", "-w", "-I" + REMILL_INC, src, "-o", tool])
    word = code_words(so)
    no = set(run([tool], input="\n".join(word[pc] for pc in pcs)).split())
    left = [pc for pc in pcs if word[pc] in no]
    plain = decode({word[pc] for pc in left}, "--mcpu=cortex-a53") if left else {}
    real = [pc for pc in left if word[pc] in plain]
    valid = decode(set(word.values()), "--mattr=+all") if real else {}
    real = {hex(pc): plain[word[pc]] for pc in real if not in_data(pc, word, valid)}
    return real, len(left) - len(real), len(pcs) - len(left)


def code_words(so):
    """Every instruction word of an ELF's executable sections: address -> hexadecimal."""
    b, out = open(so, "rb").read(), {}
    shoff, = struct.unpack_from("<Q", b, 40)
    for i in range(struct.unpack_from("<H", b, 60)[0]):
        _, typ, flags, addr, off, size = struct.unpack_from("<IIQQQQ", b, shoff + 64 * i)
        if typ == 1 and flags & 4:
            for k, (w,) in enumerate(struct.iter_unpack("<I", b[off:off + size // 4 * 4])):
                out[addr + 4 * k] = "%08x" % w
    return out


def both_nan(a, b):
    """Two 8-byte register values that differ only where both hold a NaN: which one an operation returns (its sign,
    its payload) is arm64's choice on one side, and on the other the host's, which wasm does not define."""
    x, y = int.from_bytes(a, "little"), int.from_bytes(b, "little")
    if x & 0x7FFFFFFFFFFFFFFF > 0x7FF << 52 and y & 0x7FFFFFFFFFFFFFFF > 0x7FF << 52:
        return True
    return all(p == q or (p & 0x7FFFFFFF > 0x7F800000 and q & 0x7FFFFFFF > 0x7F800000)
               for p, q in ((x & 0xFFFFFFFF, y & 0xFFFFFFFF), (x >> 32, y >> 32)))


def lifter_id():
    """What conformance results depend on: the lifter, its semantics and the tests themselves."""
    h = hashlib.sha256()
    for f in ("build/nativelib/c/elfconv/build/lifter/elflift",
              "build/nativelib/c/elfconv/build/backend/remill/lib/Arch/AArch64/Runtime/aarch64.bc",
              "nativelib/c/tools/rebias.cpp", "nativelib/c/rt/ecv_interp.inc", "nativelib/c/conform/gen.py", "nativelib/c/conform/run.c"):
        with open(os.path.join(ROOT, f), "rb") as fh:
            h.update(fh.read())
    h.update(b"two oracles" if os.access(os.path.join(ROOT, QEMU), os.X_OK) else b"one oracle")
    return h.hexdigest()[:16]


def translator_id():
    """What a library's module depends on besides the library: every tool and script that translates it, the compiler
    and its options, the runtime's exports and its interpreter (which instructions it reports as interpreted). Not this
    file: a change to how it translates (lift.sh's arguments, the parts, the cached fields) must change the version here."""
    h = hashlib.sha256(b"module cache 2\n" + lifter_id().encode())
    for f in ("build/nativelib/c/tools/rebias", "build/nativelib/c/tools/split", "build/nativelib/c/tools/interp_check",
              "build/nativelib/c/tools/pieces", "nativelib/c/tools/split.cpp", "nativelib/c/tools/pieces.cpp", "nativelib/c/lift.sh", "nativelib/c/module.sh", "nativelib/c/stamp.py",
              "nativelib/c/rebase.py", "nativelib/c/funcs.py", "nativelib/c/eh.py", "nativelib/c/stack.py",
              "nativelib/c/rt/exports.txt", "nativelib/c/rt/interp_check.cpp"):
        with open(os.path.join(ROOT, f), "rb") as fh:
            h.update(f.encode() + b"\0" + hashlib.sha256(fh.read()).digest())
    h.update(run(["emcc", "--version"]).encode())
    h.update(("%s %x %d %s" % (os.environ.get("OPT", "-O3"), LINK0, PART_BYTES, os.environ.get("ECV_COVERAGE", ""))).encode())
    return h.hexdigest()[:16]


def cache_key(tid, path, prefix, entry, hot=()):
    with open(path, "rb") as f:
        lib = hashlib.sha256(f.read()).hexdigest()
    key = "%s %s %s %s" % (tid, lib, prefix, entry)
    if hot:
        key += " hot " + hashlib.sha256(" ".join("%x" % x for x in sorted(hot)).encode()).hexdigest()
    return hashlib.sha256(key.encode()).hexdigest()[:32]


def read_profiles(files):
    """tools/coverage.py --profile's: library -> the offsets of its functions that ran."""
    hot = {}
    for f in files:
        with open(f) as fh:
            for line in fh:
                p = line.split()
                if len(p) >= 2:
                    hot.setdefault(p[0], set()).update(int(x, 16) for x in p[1:])
    return hot


def cache_store(key, wasm, r):
    """Puts a module and what its report says of it in the cache, whole or not at all."""
    os.makedirs(CACHE, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix=key + ".", dir=CACHE)
    os.chmod(tmp, 0o755)
    shutil.copyfile(wasm, os.path.join(tmp, "module.wasm"))
    if os.path.exists(wasm + ".cold"):
        shutil.copyfile(wasm + ".cold", os.path.join(tmp, "module.cold.wasm"))
    with open(os.path.join(tmp, "report.json"), "w") as f:
        json.dump({k: r[k] for k in CACHED if k in r}, f, indent=1)
    dest = os.path.join(CACHE, key)
    if os.path.exists(dest) and "conformance_differ" in r:  # one kept without the conformance test: this one replaces it
        old = tempfile.mkdtemp(prefix=key + ".old.", dir=CACHE)
        try:
            os.rename(dest, os.path.join(old, "x"))
        except OSError:
            pass
        shutil.rmtree(old)
    try:
        os.rename(tmp, dest)
    except OSError:  # another build stored it first
        shutil.rmtree(tmp)


def same_result(x, y):
    """'same', 'known' (only which NaN it is differs) or 'differs'."""
    if x == y:
        return "same"
    if "signal" in x + y:
        return "differs"
    x, y = bytes.fromhex(x), bytes.fromhex(y)
    return "known" if len(x) == len(y) and all(
        x[i:i + 8] == y[i:i + 8] or both_nan(x[i:i + 8], y[i:i + 8]) for i in range(0, len(x), 8)) else "differs"


def compare_results(o):
    """What nativelib/c/conform/build.sh left in o: instruction word -> [verdict, instruction], with
    verdict 'same', 'known' (only which NaN it is differs), 'untranslated',
    'unverified' (no oracle has the instruction) or 'differs', from any oracle that has it."""
    def load(f):
        with open(os.path.join(o, f)) as fh:
            return {(l.split()[0], l.split()[1]): l.split()[2] for l in fh if l.strip()}

    oracles, b = [x for x in (load("oracle.txt"), load("oracle2.txt")) if x], load("translated.txt")
    tests = {}
    for f in glob.glob(os.path.join(o, "part*/tests.inc")):
        with open(f) as fh:
            tests.update(re.findall(r'T\((\w+), "[^:]+: (.*)"\)', fh.read()))
    order = ["unverified", "same", "known", "differs", "untranslated"]  # the worst of an instruction's results counts
    found = {}
    for w, insn in tests.items():
        verdicts = []
        for k in map(str, range(6)):
            y, xs = b.get((w, k)), [a.get((w, k)) for a in oracles]
            if y == "untranslated":
                verdicts.append(y)
            elif not y or not xs or None in xs:  # it did not run
                verdicts.append("differs")
            else:
                verdicts += [same_result(x, y) for x in xs if x != "signal4"] or ["unverified"]  # SIGILL: not there
        found[w] = [max(verdicts, key=order.index), insn]
    return found


def conformance(out, sos):
    """Runs nativelib/c/conform on the rebased libraries, for the instructions not yet tested with this
    lifter; returns the number of tests (all, and run now) and, per library, the instructions whose
    results differ ('known' when only which NaN it is does)."""
    o = os.path.join(out, "conform")
    os.makedirs(o, exist_ok=True)
    cache_file = os.path.join(ROOT, "build/nativelib/c/conform-cache", lifter_id() + ".json")
    cache = {}
    if os.path.exists(cache_file):
        with open(cache_file) as f:
            cache = json.load(f)
    skip = os.path.join(o, "skip.txt")
    with open(skip, "w") as f:
        f.write("\n".join(cache))
    run([os.path.join(HERE, "conform/build.sh")] + sos, env=dict(os.environ, O=o, CONFORM_SKIP=skip))
    new = compare_results(o)
    if new:
        cache.update(new)
        os.makedirs(os.path.dirname(cache_file), exist_ok=True)
        with open(cache_file + ".tmp", "w") as f:
            json.dump(cache, f)
        os.replace(cache_file + ".tmp", cache_file)
    by_lib, n = {}, 0
    with open(os.path.join(o, "users.txt")) as f:
        for word, *users in map(str.split, f):
            n += 1
            verdict, insn = cache[word]
            if verdict not in ("same", "untranslated"):  # (undecoded() reports those the library reaches)
                for lib in users:
                    by_lib.setdefault(lib, []).append({"word": word, "insn": insn, "known": verdict == "known"})
    return {"tests": n, "run": len(new), "by_lib": by_lib}


def c_ident(lib):
    """libandroidx.graphics.path.so -> androidx_graphics_path: the translated module's symbol prefix."""
    s = re.sub(r"\.so$", "", re.sub(r"^lib", "", lib))
    return "ecv_" + re.sub(r"[^A-Za-z0-9_]", "_", s)


def finish(report, out, t0, objects):
    report["seconds"] = round(time.time() - t0, 1)
    with open(os.path.join(out, "report.json"), "w") as f:
        json.dump(report, f, indent=1)
    print("%d arm64 libraries (%.1f s)" % (len(report["libraries"]), report["seconds"]))
    for r in report["libraries"]:
        if r["status"] == "translated":
            print("  translated %-34s entry %s, %d Java_* exports, %d imports%s" % (
                r["library"], r["entry"], len(r["java_exports"]), r["imports"], " (cached)" if r.get("cached") else ""))
            if r["stack_switches"]:
                print("             may change stacks at +%s, which needs JSPI in the browser" %
                      ", +".join(r["stack_switches"]))
        else:
            print("  refused    %-34s %s" % (r["library"], "; ".join(r["reasons"])))
    print("objects: %s" % os.path.join(out, "objects.txt") if objects else "libraries: %s" % os.path.join(out, "lib"))


def option(name):
    """Every value of a repeated option NAME VALUE."""
    a = sys.argv[1:]
    return [a[i + 1] for i in range(len(a) - 1) if a[i] == name]


def main():
    valued = ("--imports", "--extension", "--profile")
    args = [a for i, a in enumerate(sys.argv[1:]) if not a.startswith("--") and (i == 0 or sys.argv[i] not in valued)]
    allow_missing = "--allow-missing" in sys.argv
    no_verify = "--no-verify" in sys.argv
    as_modules = "--objects" not in sys.argv
    extensions = [os.path.abspath(x) for x in option("--extension")]
    profile = read_profiles(option("--profile"))
    if len(args) < 2:
        sys.exit(__doc__)
    if not shutil.which("emcc") or not shutil.which("em++"):
        sys.exit("emcc is not on the PATH: source emsdk_env.sh first")
    out = os.path.abspath(args[0])
    sources = []
    for a in args[1:]:
        sources += sorted(glob.glob(os.path.join(a, "*.so"))) if os.path.isdir(a) else [a]
    if not sources:
        sys.exit("no .so given")
    so_dir, work, obj = (os.path.join(out, d) for d in ("so", "work", "obj"))
    for d in (so_dir, work, obj):
        os.makedirs(d, exist_ok=True)
    t0 = time.time()
    for s in sources:
        shutil.copyfile(s, os.path.join(so_dir, os.path.basename(s)))
    have = runtime_imports()
    for f in option("--imports"):
        with open(f) as fh:
            have |= set(fh.read().split())

    report = {"sources": [os.path.abspath(s) for s in sources], "libraries": []}
    ok = []
    info = {os.path.basename(s): elf_info(os.path.join(so_dir, os.path.basename(s))) for s in sources}
    shipped = set(info)
    # (java.wasm for every app always has them.)
    gles = report["gles"] = as_modules or any(uses_gles(os.path.join(so_dir, x), info[x][2]) for x in info)
    if gles:
        have |= gles_imports()

    def closure(lib, seen=()):
        """The libraries given that lib needs, directly or not, each after the ones it needs itself."""
        order = []
        for nd in info[lib][0]:
            if nd in shipped and nd not in seen and nd != lib:
                for x in closure(nd, (*seen, lib)) + [nd]:
                    if x not in order:
                        order.append(x)
        return order

    for lib in sorted(info, key=lambda x: (len(closure(x)), x)):  # a library after those it needs
        path = os.path.join(so_dir, lib)
        needed, exports, imports, span, _ = info[lib]
        r = {"library": lib, "size": os.path.getsize(path), "needed": needed}
        reasons = []
        r["loads_first"] = closure(lib)
        linked = set().union(*(info[x][4] for x in r["loads_first"])) if r["loads_first"] else set()
        # The system's other libraries. One it lists but imports nothing from (a build system's habit) is no obstacle.
        system = [nd for nd in needed if nd not in shipped and nd not in SYSTEM_LIBS]
        missing = sorted(i for i, weak in imports.items() if i not in have and i not in linked and not weak)
        r["imports"], r["missing_imports"] = len(imports), missing
        if missing:
            reasons.append("%d imports the runtime lacks%s: %s%s" % (
                len(missing), " (of libc or %s)" % ", ".join(system) if system else "", ", ".join(missing[:12]),
                ", ..." if len(missing) > 12 else ""))
        if span >= LINK_STEP:
            reasons.append("image larger than %d MB" % (LINK_STEP >> 20))
        r["java_exports"] = [e for e in exports if e.startswith("Java_")]
        r["has_jni_onload"] = "JNI_OnLoad" in exports
        blocking = [x for x in reasons if not (allow_missing and "imports the runtime lacks" in x)]
        r["status"] = "refused" if blocking else "translated"
        r["reasons"] = reasons
        report["libraries"].append(r)
        if not blocking:
            if not exports:
                r["status"], r["reasons"] = "refused", reasons + ["exports no function"]
                continue
            entry = "JNI_OnLoad" if r["has_jni_onload"] else (r["java_exports"] or exports)[0]
            ok.append((lib, path, entry, r))

    def refuse_dependents():
        """A library that needs a refused one cannot be loaded either."""
        status = {r["library"]: r for r in report["libraries"]}
        for r in report["libraries"]:  # in dependency order
            bad = [x for x in r["loads_first"] if status[x]["status"] == "refused"]
            if r["status"] == "translated" and bad:
                refuse(r, "needs %s, which was refused" % ", ".join(bad))
        return [x for x in ok if x[3]["status"] == "translated"]

    ok = refuse_dependents()

    # Modules: a library already translated, in the cache. One kept without the conformance test is no hit if it must run.
    tid, hits = translator_id() if as_modules else None, {}
    for lib, path, entry, r in ok if as_modules else ():
        r["cache_key"] = key = cache_key(tid, path, c_ident(lib), entry, profile.get(lib, ()))
        rec = os.path.join(CACHE, key)
        if os.path.exists(os.path.join(rec, "module.wasm")):
            with open(os.path.join(rec, "report.json")) as f:
                kept = json.load(f)
            if no_verify or "conformance_differ" in kept:
                hits[lib] = rec
                r.update(kept, cached=True)
    report["translator"] = tid

    def refuse_differing(r):
        bad = r.get("conformance_differ", [])
        if bad and not allow_missing:
            refuse(r, "%d instructions translate differently from arm64: %s" % (
                len(bad), ", ".join(d["insn"] for d in bad[:6])))

    def refuse_undecoded(r):
        und = r["undecoded"]
        if und and not allow_missing:
            refuse(r, "%d instructions the lifter cannot translate: %s" % (
                len(und), ", ".join(sorted(set(m.split()[0] for m in und.values()))[:8])))

    # Translate, each library at its own link address (modules: all at the same one).
    for i, (lib, path, entry, r) in enumerate(ok):
        if lib in hits:
            refuse_undecoded(r)
            refuse_differing(r)
            continue
        prefix, link = c_ident(lib), LINK0 + (0 if as_modules else i * LINK_STEP)
        r.update(prefix=prefix, link=hex(link), entry=entry)
        t = time.time()
        run([os.path.join(HERE, "lift.sh"), path, prefix, hex(link), entry], env=dict(os.environ, W=work))
        if not os.path.exists(os.path.join(work, prefix + ".lib.bc")):
            raise RuntimeError("lift.sh produced no %s.lib.bc" % prefix)
        r["translate_s"] = round(time.time() - t, 2)
        # Instructions the lifter could not decode: each became a warning call at its address.
        und, r["unreachable"], r["interpreted"] = undecoded(os.path.join(work, prefix + ".lib.bc"), os.path.join(work, prefix + ".so"))
        r["undecoded"] = und
        # Functions that may change stacks (stack.py, rt/fibers.inc), which needs JSPI. Reported, not refused: a
        # library may hold them and the program never use them.
        r["stack_switches"] = [hex(f - link) for f in eh.analyse(
            os.path.join(work, prefix + ".so"), os.path.join(work, prefix + ".funcs"))["switch"]]
        refuse_undecoded(r)
    ok = refuse_dependents()

    # The conformance test over every translated library: each distinct data-processing instruction,
    # run as real arm64 code (unkernel) and translated, every register compared.
    fresh = [r for lib, *_, r in ok if r["status"] == "translated" and lib not in hits]
    if not no_verify and fresh:
        t = time.time()
        found = conformance(out, [os.path.join(work, r["prefix"] + ".so") for r in fresh])
        report["conformance"] = {"tests": found["tests"], "run": found["run"], "seconds": round(time.time() - t, 1)}
        for r in fresh:
            diffs = found["by_lib"].get(r["prefix"] + ".so", [])
            r["conformance_known"] = [d for d in diffs if d["known"]]
            r["conformance_differ"] = [d for d in diffs if not d["known"]]
            refuse_differing(r)
    ok = refuse_dependents()

    # Compile what passed.
    objects, pieces_to_build = [], []
    lib_out = os.path.join(out, "lib")
    if as_modules:
        shutil.rmtree(lib_out, ignore_errors=True)
        os.makedirs(lib_out)
    for lib, path, entry, r in ok:
        if lib in hits:
            shutil.copy(path, os.path.join(lib_out, lib))
            shutil.copyfile(os.path.join(hits[lib], "module.wasm"), os.path.join(lib_out, lib + ".wasm"))
            if os.path.exists(os.path.join(hits[lib], "module.cold.wasm")):
                shutil.copyfile(os.path.join(hits[lib], "module.cold.wasm"), os.path.join(lib_out, lib + ".cold.wasm"))
            continue
        bc, prefix = os.path.join(work, r["prefix"] + ".lib.bc"), r["prefix"]
        parts = -(-os.path.getsize(bc) // PART_BYTES)
        for old in glob.glob(os.path.join(work, prefix + ".part.*.bc")) + glob.glob(os.path.join(work, prefix + ".piece.*.bc")):
            os.remove(old)
        if as_modules:  # tools/pieces.cpp: the image left out; with a profile, two modules
            hot = profile.get(lib)
            args = [os.path.join(HERE, "jammy.sh"), os.path.join(ROOT, "build/nativelib/c/tools/pieces"), bc,
                    os.path.join(work, prefix + ".piece"), prefix, str(max(parts, 2 if hot else 1))]
            if hot:
                with open(os.path.join(work, prefix + ".hot"), "w") as f:
                    f.write("".join("%x\n" % x for x in sorted(hot)))
                args.append(os.path.join(work, prefix + ".hot"))
            n_main, n_cold = map(int, run(args).split())
            built = os.path.join(obj, prefix + ".wasm")
            t = time.time()
            env = dict(os.environ, OPT=os.environ.get("OPT", "-O3"), SO=path)
            run([os.path.join(HERE, "module.sh"), prefix, built] +
                [os.path.join(work, "%s.piece.main.%d.bc" % (prefix, i)) for i in range(n_main)],
                env=dict(env, IMAGE=os.path.join(work, prefix + ".so")))
            if n_cold:
                run([os.path.join(HERE, "module.sh"), prefix, built + ".cold"] +
                    [os.path.join(work, "%s.piece.cold.%d.bc" % (prefix, i)) for i in range(n_cold)], env=dict(env, COLD=built))
                r["cold_size"] = os.path.getsize(built + ".cold")
            r["compile_s"] = round(time.time() - t, 1)
            r["module_size"] = os.path.getsize(built)
            cache_store(r["cache_key"], built, r)
            shutil.copy(path, os.path.join(lib_out, lib))
            os.replace(built, os.path.join(lib_out, lib + ".wasm"))
            if n_cold:
                os.replace(built + ".cold", os.path.join(lib_out, lib + ".cold.wasm"))
            continue
        if parts == 1 and not as_modules:
            pieces_to_build.append((bc, os.path.join(obj, prefix + ".o")))
            continue
        # A large library in one piece takes the compiler more memory than most machines have.
        if parts > 1:
            run([os.path.join(HERE, "jammy.sh"), os.path.join(ROOT, "build/nativelib/c/tools/split"), bc,
                 os.path.join(work, prefix + ".part"), prefix, str(parts)])
        pieces = [bc] if parts == 1 else [os.path.join(work, "%s.part.%d.bc" % (prefix, i)) for i in range(parts)]
        pieces_to_build += [(p, os.path.join(obj, "%s.%d.o" % (prefix, i))) for i, p in enumerate(pieces)]

    if as_modules:
        return finish(report, out, t0, False)

    def compile_piece(m):
        run(["emcc", "-pthread", "-O3", "-Wno-override-module", "-c", m[0], "-o", m[1]])
        return m[1]

    with concurrent.futures.ThreadPoolExecutor(int(os.environ.get("JOBS", "3"))) as pool:
        objects += pool.map(compile_piece, pieces_to_build)
    rt_inc = os.path.join(HERE, "rt")
    if ok:
        flags = ["-I" + JNI_INC, "-I" + JNI_INC + "/linux", "-I" + rt_inc, "-I" + REMILL_INC, "-Wno-deprecated-declarations"]
        if extensions:
            with open(os.path.join(out, "extensions.h"), "w") as f:
                f.write("".join('#include "%s"\n' % x for x in extensions))
            flags.append('-DECV_EXTENSIONS="%s"' % os.path.join(out, "extensions.h"))
        run(["em++", "-pthread", "-O2", "-std=c++20", "-mexception-handling"] + flags + (["-DECV_GLES"] if gles else []) +
            ["-c", os.path.join(rt_inc, "ecv_rt.cpp"), "-o", os.path.join(obj, "ecv_rt.o")])
        objects.append(os.path.join(obj, "ecv_rt.o"))
    with open(os.path.join(out, "objects.txt"), "w") as f:
        f.write("".join(o + "\n" for o in objects))
    # What the link needs besides: musl's printf rounds long double to double unless asked.
    with open(os.path.join(out, "link.txt"), "w") as f:
        f.write("-sPRINTF_LONG_DOUBLE=1\n")
        for js in ("fibers.js", "sockets.js"):
            f.write("--js-library\n%s\n" % os.path.join(rt_inc, js))
        if gles:
            f.write("-sMIN_WEBGL_VERSION=2\n-sMAX_WEBGL_VERSION=2\n-sFULL_ES2=1\n")
    finish(report, out, t0, True)


if __name__ == "__main__":
    main()
