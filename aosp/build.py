"""SPIKE COPY of packages/android-browser/aosp-wasm/build.py, built with -pthread and JS-based
exceptions/longjmp so it links into java.wasm. Original doc follows.

Generate build.ninja that compiles AOSP's host libandroid_runtime (hwui, Skia, minikin, ...) with emcc.

    python3 -I build.py <aosp-root> <out-dir> [--only mod,mod]
    ninja -C <out-dir>

Sources, flags and include dirs come from the projects' own Android.bp (bp.py); what Soong would have
generated (aconfig flag headers) is generated here; what the browser has no use for (binder, input,
Rust, TFLite) is pruned and stubbed in motu_stubs/. Nothing in the AOSP tree is edited: patches live
in patches/ and are applied to a copy of the file when a source is listed in PATCHED.
"""

import glob
import json
import os
import shutil
import re
import shlex
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bp  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))

# Soong target branches the wasm build takes: a host that is neither Windows nor a specific OS.
TARGETS = ["host", "not_windows", "linux", "glibc"]

ROOT_MODULE = "libandroid_runtime"

# Libraries the browser runtime does not need (input, binder, Rust FFI, ML): not compiled, not linked.
PRUNE = {
    "libinput", "libbinder", "libbinder_ndk", "libgui_window_info_static", "iinputflinger_aidl_lib_static",
    "libandroid_runtime_lazy", "libinput_from_rust_to_cpp", "libinput_rust_ffi", "libtflite_static",
    "libminikin_rust_ffi", "libminikin_from_rust_to_cpp", "libflags_rust_cpp_bridge",
    "libziparchive_for_incfs", "com.android.input.flags-aconfig-cc",
    "android.companion.virtualdevice.flags-aconfig-cc", "libguiflags", "libPlatformProperties",
    "libkernelconfigs", "libincfs-utils", "toolbox_input_labels", "server_configurable_flags", "libtracing_perfetto",
}

# Per-module defines Soong would get from the platform (emcc's target is neither Linux nor macOS).
_DNG = ["-DqMacOS=0", "-DqWinOS=0", "-DqLinux=1"]
EXTRA_FLAGS = {"libdng_sdk": _DNG, "libskia": _DNG,
               "libutils": ["-frtti"], "libutils_binder": ["-frtti"]}  # hwui dynamic_casts RefBase subclasses
# Sources a module needs on this host that its Android.bp selects elsewhere (root-relative), or that
# stand in for what was pruned (motu_stubs/, absolute).
EXTRA_SRCS = {
    "libjpeg": ["external/libjpeg-turbo/jsimd_none.c"],  # no SIMD port for wasm: the portable paths
    "libandroidfw": ["system/incremental_delivery/incfs/util/map_ptr.cpp"],  # host FileMap, no IncFs
    "libandroid_runtime": [os.path.join(HERE, "motu_stubs", "runtime_dropped.cpp"),
                           os.path.join(HERE, "motu_stubs", "tracing_perfetto.cpp"),
                           # The frame path's ImageReader, which Robolectric's own build adds to the host.
                           # r1 keeps these under host_linux (with SQLite and Binder); r36's bootstrap
                           # registers them on every host.
                           "frameworks/base/core/jni/android_util_AssetManager.cpp",
                           "frameworks/base/core/jni/android_content_res_ApkAssets.cpp",
                           "frameworks/base/core/jni/android_text_Hyphenator.cpp",
                           "frameworks/base/media/jni/android_media_ImageReader.cpp",
                           "frameworks/base/media/jni/android_media_Utils.cpp",
                           "system/core/libgrallocusage/GrallocUsageConversion.cpp"],
}
# Per-module include dirs (root-relative) Soong reaches through dependencies we do not model.
EXTRA_INCLUDES = {"libandroid_runtime": ["system/core/libgrallocusage/include", "frameworks/native/libs/tracing_perfetto/include"], "libharfbuzz_ng": ["external/icu/icu4c/source/common"]}

# Branches beyond TARGETS a module needs: Skia keeps its host config (and RAW codec) under host_linux.
EXTRA_TARGETS = {"libskia": ["host_linux"]}

# --gl: Skia with its Ganesh GL backend on WebGL2, for the live surface (android-lagoon-webgl-surface.md).
# The android target's GPU and SkSL->GLSL sources, minus what is tied to Android's buffers, EGL or
# Vulkan; the interface is CanvasKit's (Emscripten's WebGL). Built into its own out dir: the CPU build,
# which evidence frames come from, is untouched.
GL = "--gl" in sys.argv
GL_DROP = re.compile(r"AHardwareBuffer|/android/|/egl/|/vk/|Vulkan|SkSL(HLSL|Metal|SPIRV|WGSL)|SPIRVtoHLSL")
GL_SRCS = ["src/gpu/ganesh/gl/webgl/GrGLMakeNativeInterface_webgl.cpp"]
GL_FLAGS = ["-DSK_GANESH", "-DSK_GL", "-DSK_DISABLE_LEGACY_SHADERCONTEXT"]

# Soong's global include dirs, added to every module (build/soong/cc/config/global.go).
GLOBAL_INCLUDES = ["system/core/include", "system/logging/liblog/include", "frameworks/native/include",
                   "frameworks/native/opengl/include", "libnativehelper/include_jni",
                   "system/incremental_delivery/incfs/util/include", "hardware/libhardware/include",
                   "frameworks/av/media/ndk/include"]  # androidfw: map_ptr (header-only off-device)

# libandroid_runtime sources that belong to input/events and pull in pruned libraries.
RUNTIME_DROP = {
    "android_view_InputDevice.cpp", "android_view_KeyCharacterMap.cpp", "android_view_KeyEvent.cpp",
    "android_view_MotionEvent.cpp", "android_view_VelocityTracker.cpp", "android_view_VerifiedKeyEvent.cpp",
    "android_view_VerifiedMotionEvent.cpp", "android_util_EventLog.cpp", ":deviceproductinfoconstants_aidl",
    "android_util_jar_StrictJarFile.cpp",
}

BASE_FLAGS = [
    "-w", "-O2", "-g0", "-DNDEBUG", "-D__STDC_FORMAT_MACROS", "-D__STDC_CONSTANT_MACROS",
    "-D_FILE_OFFSET_BITS=64", "-DMOTU_WASM=1", "-DFMT_CONSTEVAL=", "-fno-exceptions",
    # SPIKE (wasm JVM): linked into java.wasm, so built as it is: threads (shared memory, atomics) and
    # Emscripten's own setjmp/longjmp and exceptions (Asyncify cannot handle wasm exception handling).
    "-pthread",
    # glibc reaches <stdlib.h> through other headers; AOSP code relies on that.
    "-include", "stdlib.h",
    "-DXML_DEV_URANDOM",  # expat: entropy from /dev/urandom (emscripten provides it)
    "-Wno-invalid-specialization",
    "-D_GNU_SOURCE",  # clang predefines it for C++ on Linux hosts; not for emscripten
]
# libc++ in emscripten includes less transitively than the one AOSP builds against.
CXX_PRELUDE = os.path.join(HERE, "motu_stubs", "cxx_prelude.h")
CPP_STD = {"experimental": "gnu++2b", "c++17": "gnu++17", "gnu++17": "gnu++17", "c++20": "gnu++20",
           "gnu++20": "gnu++20", "c++2a": "gnu++20", "gnu++2a": "gnu++20"}

# A dependency replaced by another. libnativehelper_lazy dlopen()s libnativehelper at run time, which
# one static wasm module cannot; Robolectric's runtime links the OpenJDK flavour statically instead
# (libnativehelper_jvm, backported from r36: r1 does not have it).
SUBSTITUTE = {"libnativehelper_lazy": "libnativehelper_jvm"}
DEP_KEYS = ("static_libs", "whole_static_libs", "shared_libs", "header_libs")
COMPILED_KINDS = ("cc_library", "cc_library_static", "cc_library_host_static", "cc_library_shared",
                  "cc_library_shared_for_libandroid_runtime", "cc_object")


class Build:
    def __init__(self, root, out):
        self.root = os.path.abspath(root)
        self.out = os.path.abspath(out)
        self.tree = bp.Tree(self.root, TARGETS, extra_targets=EXTRA_TARGETS,
                            excluded_dirs=("external/icu/icu4j", "frameworks/native/services", "bionic/tests"))
        self.export_memo = {}
        self.unhandled = []
        self.gen_dirs = {}

    def mod(self, name):
        return self.tree.modules.get(name)

    def props(self, name):
        p = self.tree.resolved(name)
        if name == ROOT_MODULE:
            p["srcs"] = [s for s in p.get("srcs", []) if s not in RUNTIME_DROP]
        for k in DEP_KEYS + ("generated_headers",):
            p[k] = [SUBSTITUTE.get(d, d) for d in p.get(k, []) if d not in PRUNE]
        if GL and name == "libskia":
            android = self.mod(name).props.get("target", {}).get("android", {}).get("srcs", [])
            have = set(p.get("srcs", []))
            gpu = [x for x in android if ("/gpu/" in x or "/sksl/codegen/" in x) and not GL_DROP.search(x) and x not in have]
            p["srcs"] = p.get("srcs", []) + gpu + GL_SRCS
            p["cflags"] = p.get("cflags", []) + GL_FLAGS
        return p

    def path(self, name, rel):
        return os.path.normpath(os.path.join(self.mod(name).dir, rel))

    # --- headers: what a dependency makes visible to whoever depends on it --------------------------
    def exported(self, name):
        if name in self.export_memo:
            return self.export_memo[name]
        self.export_memo[name] = []  # cycle guard
        m = self.mod(name)
        if m is None:
            gen = self.generated(name)
            self.export_memo[name] = [gen] if gen else []
            return self.export_memo[name]
        p = self.props(name)
        dirs = [self.path(name, d) for d in p.get("export_include_dirs", []) + p.get("export_system_include_dirs", [])]
        if m.kind == "cc_aconfig_library":
            dirs.append(self.aconfig(name, p))
        reexport = (p.get("export_header_lib_headers", []) + p.get("export_static_lib_headers", [])
                    + p.get("export_shared_lib_headers", []) + p.get("export_generated_headers", []))
        if m.kind == "cc_library_headers":
            reexport += p.get("header_libs", []) + p.get("static_libs", []) + p.get("shared_libs", [])
        for d in reexport:
            if d not in PRUNE:
                dirs += self.exported(d)
        self.export_memo[name] = dirs
        return dirs

    def generated(self, name):
        """A generated-header module we know how to stand in for (stub headers shipped in motu_stubs/)."""
        stub = os.path.join(HERE, "motu_stubs", "gen", name)
        return stub if os.path.isdir(stub) else None

    def aconfig(self, name, p):
        decl = self.props(p["aconfig_declarations"])
        package = decl["package"]
        out = os.path.join(self.out, "gen", name)
        os.makedirs(out, exist_ok=True)
        flags = []
        for src in decl.get("srcs", []):
            with open(self.path(p["aconfig_declarations"], src), encoding="utf-8") as f:
                flags += re.findall(r'flag\s*{[^}]*?name:\s*"([^"]+)"', f.read(), re.S)
        ident = package.replace(".", "_")
        ns = package.replace(".", "::")
        body = "\n".join(f"inline bool {fl}() {{ return false; }}" for fl in flags)
        cfns = "\n".join(f"static inline bool {ident}_{fl}() {{ return false; }}" for fl in flags)
        with open(os.path.join(out, f"{ident}.h"), "w") as f:
            f.write(f"// generated by motu build.py from {package}: every flag at its default (false)\n"
                    f"#pragma once\n#ifdef __cplusplus\nnamespace {ns} {{\n{body}\n}}\n"
                    f"#define {ident.upper()}_STUB 1\nextern \"C\" {{\n#endif\n#include <stdbool.h>\n{cfns}\n"
                    f"#ifdef __cplusplus\n}}\n#endif\n")
        return out

    # --- the closure from the runtime module ------------------------------------------------------------
    def closure(self):
        seen, order = set(), []

        def walk(n):
            if n in seen or n in PRUNE:
                return
            seen.add(n)
            if self.mod(n) is None:
                if not self.generated(n):
                    self.unhandled.append(("missing module", n))
                return
            p = self.props(n)
            for k in DEP_KEYS:
                for d in p.get(k, []):
                    walk(d)
            order.append(n)

        walk(ROOT_MODULE)
        return order

    def sources(self, name, p):
        out = []
        excluded = set()
        for e in p.get("exclude_srcs", []):
            excluded.update(glob.glob(self.path(name, e), recursive=True))
        for s in p.get("srcs", []):
            if s.startswith(":"):
                fg = self.mod(s[1:])
                if fg is not None and fg.kind == "filegroup":
                    fp = self.props(s[1:])
                    for fs in fp.get("srcs", []):
                        out += sorted(glob.glob(self.path(s[1:], fs), recursive=True))
                else:
                    self.unhandled.append((name, f"generated source {s}"))
                continue
            matches = sorted(glob.glob(self.path(name, s), recursive=True)) if "*" in s else [self.path(name, s)]
            out += [m for m in matches if m not in excluded]
        out += [os.path.join(self.root, e) for e in EXTRA_SRCS.get(name, [])]
        return [s for s in out if s.endswith((".c", ".cc", ".cpp", ".cxx"))]

    def flags(self, name, p, cxx):
        fl = list(BASE_FLAGS)
        own = p.get("cflags", []) + (p.get("cppflags", []) if cxx else p.get("conlyflags", []))
        for f in own:  # "-include stdio.h" is two arguments; '-DLOG_TAG="HWUI"' keeps its quotes
            fl += f.split() if (" " in f and '"' not in f) else [f]
        fl += EXTRA_FLAGS.get(name, [])
        if cxx:
            fl.append("-std=" + CPP_STD.get(p.get("cpp_std", ""), "gnu++20"))
            if p.get("rtti"):
                fl.append("-frtti")
            fl += ["-include", CXX_PRELUDE]
        else:
            fl.append("-std=" + p.get("c_std", "gnu17").replace("experimental", "gnu2x"))
        # Werror and warnings off; drop flags emcc rejects.
        fl = [f for f in fl if not f.startswith(("-Werror", "-Wall", "-Wextra", "-mfpu", "-march", "-msse",
                                                "-mavx", "-mssse", "-flto", "-fwhole-program"))]
        # SPIKE (wasm JVM): SIMD_MODULES=libskia,... builds those with wasm SIMD, SSE4.1 intrinsics
        # translated by Emscripten: Skia's blitters and raster pipeline take their SSE paths.
        if name in os.environ.get("SIMD_MODULES", "").split(","):
            fl += ["-msimd128", "-msse4.1"]
        # Exceptions are wasm's own (-fwasm-exceptions), never emscripten's JS ones: those route every
        # call inside a try through a JS `invoke_*` import, which JSPI then treats as suspending — and
        # a suspension through Skia's global constructors has no WebAssembly.promising to land in.
        # SPIKE (wasm JVM): -fexceptions stays Emscripten's JS exceptions, as java.wasm's (see BASE_FLAGS).
        incs = [os.path.join(HERE, "patches", "include"), os.path.join(HERE, "motu_stubs", "include")]
        incs += [os.path.join(self.root, d) for d in EXTRA_INCLUDES.get(name, [])]
        incs.append(self.mod(name).dir)
        incs += [self.path(name, d) for d in p.get("local_include_dirs", [])]
        incs += [os.path.join(self.root, d) for d in p.get("include_dirs", [])]
        incs += [self.path(name, d) for d in p.get("export_include_dirs", []) + p.get("export_system_include_dirs", [])]
        if self.mod(name).kind == "cc_aconfig_library":
            incs.append(self.aconfig(name, p))
        for k in DEP_KEYS + ("generated_headers",):
            for d in p.get(k, []):
                incs += self.exported(d)
        incs += [os.path.join(self.root, d) for d in GLOBAL_INCLUDES]  # Soong adds them last
        seen, uniq = set(), []
        for i in incs:
            if i not in seen:
                seen.add(i)
                uniq.append(i)
        return fl + ["-I" + i for i in uniq]

    def write(self, only=None):
        os.makedirs(self.out, exist_ok=True)
        lines = [
            "# generated by motu aosp-wasm/build.py — do not edit",
            "rule cc\n  command = emcc $flags -MD -MF $out.d -c $in -o $out\n  deps = gcc\n  depfile = $out.d\n"
            "  description = CC $in",
            "rule ar\n  command = rm -f $out && emar rcs $out @$out.rsp\n  rspfile = $out.rsp\n"
            "  rspfile_content = $in\n  description = AR $out",
        ]
        summary = {}
        libs = []
        for name in self.closure():
            m = self.mod(name)
            if m.kind not in COMPILED_KINDS:
                continue
            if only and name not in only:
                continue
            p = self.props(name)
            objs = []
            for src in self.sources(name, p):
                cxx = not src.endswith(".c")
                rel = os.path.relpath(src, self.root) if src.startswith(self.root) else "motu/" + os.path.basename(src)
                patched = os.path.join(HERE, "patches", rel)
                actual = patched if os.path.exists(patched) else src
                obj = os.path.join(self.out, "obj", name, rel + ".o")
                flags = self.flags(name, p, cxx)
                # Skia without exceptions but where they are used: Android builds all of libskia with
                # -fexceptions for SkRawCodec alone (its Android.bp says so, FIXME included). Here they are
                # Emscripten's JS exceptions: every call under a destructor's cleanup would go out to a JS
                # invoke_* and back, all through Skia's drawing.
                if name == "libskia" and not src.endswith("SkRawCodec.cpp"):
                    flags = [f for f in flags if f != "-fexceptions"]
                if src.endswith("skcms.cc"):  # SIMD through clang vectors; __SSE__ would pull in AVX headers
                    flags = [f for f in flags if f != "-msse4.1"]
                if actual != src:  # a patched copy still resolves "quoted" includes beside the original
                    flags = ["-iquote", os.path.dirname(src)] + flags
                if not cxx:
                    flags = [f for f in flags if not f.startswith("-std=gnu++")]
                lines.append(f"build {esc(obj)}: cc {esc(actual)}\n  flags = {' '.join(map(shell, flags))}")
                objs.append(obj)
            if not objs:
                continue
            lib = os.path.join(self.out, "lib", name + ".a")
            lines.append(f"build {esc(lib)}: ar {' '.join(esc(o) for o in objs)}")
            lines.append(f"build {name}: phony {esc(lib)}")
            libs.append(lib)
            summary[name] = len(objs)
        lines.append(f"build all: phony {' '.join(esc(l) for l in libs)}\ndefault all")
        with open(os.path.join(self.out, "build.ninja"), "w") as f:
            f.write("\n".join(lines) + "\n")
        with open(os.path.join(self.out, "modules.json"), "w") as f:
            json.dump({"libs": summary, "unhandled": self.unhandled}, f, indent=1)
        return summary


def esc(p):
    return p.replace("$", "$$").replace(" ", "$ ").replace(":", "$:")


def shell(f):
    return "'" + f.replace("'", "'\\''") + "'" if re.search(r"[\s\"'$<>|&;()]", f) else f


if __name__ == "__main__":
    only = {"libskia"} if GL else None
    if "--only" in sys.argv:
        only = set(sys.argv[sys.argv.index("--only") + 1].split(","))
    # backport/: files written INTO the checkout (headers included by quote from their own directory
    # cannot be shadowed by an include path). Robolectric's android-all 15 is r1-era Java whose native
    # runtime already had the host bootstrap of later releases; these are those pieces, from r36.
    backport = os.path.join(HERE, "backport")
    for d, _, fs in os.walk(backport):
        for f in fs:
            src = os.path.join(d, f)
            dst = os.path.join(sys.argv[1], os.path.relpath(src, backport))
            if not os.path.exists(dst) or open(dst, "rb").read() != open(src, "rb").read():
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copyfile(src, dst)
                print("backport", os.path.relpath(src, backport))
    b = Build(sys.argv[1], sys.argv[2])
    s = b.write(only)
    print(f"{len(s)} libraries, {sum(s.values())} sources")
    for k, v in s.items():
        print(f"  {k:36s} {v}")
    for u in b.unhandled:
        print("  unhandled:", u)
