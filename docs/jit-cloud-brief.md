# Brief: a faster JIT, with several agents in parallel (cloud session)

**Its tracks are done** (docs/jit.md, "All of it together"). The next task is [jit-calls-brief.md](jit-calls-brief.md), which
keeps this one's rules, build steps and list for accepting a change.

You lead this work and split it between agents. Everything you need is public; nothing on the user's laptop
is needed, and you cannot reach it. Read this whole brief, `docs/jit.md` and `bench/README.md` before you
run anything.

## Goal

WjASM (github.com/Scorbutics/WjASM) is OpenJDK 27 in WebAssembly: HotSpot's Zero interpreter, snapshots, and
a JIT from bytecode to wasm. Make the JIT faster **for any Java program**, measured on the bare suite
(`bench/`), which has no app and no platform in it.

Baseline (2026-12-22, laptop, one short round, so good for the order only), against HotSpot's C1:

| | Geometric mean | Furthest from C1 |
|---|--:|---|
| Single operations, warm | 14.2x | `currentThread` 678x, atomic increment 202x, Math functions 123x, `identityHashCode` 108x, lambda call 92x, recursive call 67x, `arraycopy` of 16 66x, method handle 55x, synchronized method 42x, new object 38x |
| Programs, warm | 19.2x | JSON 62x, serialization 52x, threads 50x, XML 41x, text formatting 40x, SHA-256 38x, garbage 27x |
| Programs, first run | 8.0x | threads 35x, JSON 27x, collections 20x, regex 20x |

Plain loops are already close (long arithmetic 1.2x). What costs is everything that leaves compiled code:
calls, natives, locks, allocation.

HotSpot's **C1** is the design to compare with (`src/hotspot/share/c1/` in the JDK source): simple, quick to
compile, and on an earlier measure of real frames it beat C2. Read how C1 does a thing before you design it.

## Rules

1. **Nothing for one program.** No optimisation keyed on a class, method or package of an app or of a
   benchmark. HotSpot's own intrinsics (JDK methods with a fixed meaning, `vmIntrinsics.hpp`) are fine.
2. **HotSpot's answers, always**: exceptions and their stack traces, null and bounds checks, class
   initialisation, memory ordering, monitors, GC with live references. A faster wrong answer is a failure.
3. **Snapshots must keep working.** A thread can be parked inside compiled code and go on in another
   process (docs/jit.md, "Snapshot details"). The compiled code must stay position-independent.
4. **Each optimisation has an off switch**, a `-Djit.<name>=false` read in `jit_settings`, like the others.
5. **WjASM is only a JVM.** Nothing about Android or motu goes in this repository.
6. Do not edit a workload in `bench/src` to suit a change, or loosen a test. Adding some is welcome.
7. Leave alone `docs/native-libs-*.md` and anything about native ARM64 libraries: another session's work.
8. Git: work on branches (`jit/<topic>`), and push them. **Merge to `main`, make a release or deploy
   anything only when the user asks.** Stage by explicit path, never `commit -a`. No issues or pull requests
   on other people's repositories. No personal details in commits or in requests to outside services.

## Step 1: a measured baseline, without building

```bash
git clone https://github.com/Scorbutics/WjASM && cd WjASM
mkdir -p deps out/release
curl -fL https://github.com/adoptium/temurin27-binaries/releases/download/jdk-27.0.1.1%2B4/OpenJDK27U-jdk_x64_linux_hotspot_27.0.1.1_4.tar.gz -o deps/temurin.tar.gz
echo "005e57ee860978acfeeff1be2b30f770664fe2b941e9b803c61c76992086d107  deps/temurin.tar.gz" | sha256sum -c
tar xzf deps/temurin.tar.gz -C deps          # deps/jdk-27.0.1.1+4 (x86-64)
for f in java.js java.wasm jdk.bundle.gz SHA256SUMS; do curl -fL https://github.com/Scorbutics/WjASM/releases/download/v0.1.0/$f -o out/release/$f; done
(cd out/release && sha256sum -c SHA256SUMS)

node bench/run.js out/release --rounds 1 --seconds 0.2      # 59 workloads, every answer HotSpot's
bash jit/test/jvm.sh out/release                            # 593, 82, and 24 answers three times
bash jit/test/snap.sh out/release                           # a snapshot with JIT frames
```

All of this passed with the v0.1.0 engine on the laptop, on Node 24. If something fails for you, find out
why before you change any code. If a download is refused, the environment's network policy is blocking it:
tell the user which host to allow (at least `github.com` and where it redirects release files, and
`storage.googleapis.com` for emsdk).

## Step 2: build the engine

No script does this from scratch yet. **Write it as `setup.sh` and commit it first.** What is known:

- **Tools:** emsdk **7.0.1** in `~/emsdk` (`build.sh` expects it there), clang (21 on the laptop), autoconf,
  m4, make, zip, unzip, file, python3, and for the host JDK the dev packages of alsa, cups, fontconfig,
  freetype and X11 (`libasound2-dev libcups2-dev libfontconfig1-dev libfreetype-dev libx11-dev libxext-dev
  libxrender-dev libxrandr-dev libxtst-dev libxt-dev libxi-dev`).
- **browser-jvm:** `git clone https://github.com/uhvesta/browser-jvm`, at commit
  `f04b2d4380f0c2717126c6e5dfabe7b03d3b9aa5`, into `browser-jvm/`.
- **JDK source:** the `jdk27u` archive named in `browser-jvm/MODULE.bazel` (`openjdk_src`: URL and SHA-256),
  unpacked into `deps/jdksrc` without its top directory. Then, in it, `patch -p1` with the three
  `browser-jvm/third_party/openjdk/patches/*.patch` in order, then `aot/hotspot-aot.patch`. Then
  `jit/install-hotspot.sh` from the repository. Checked: this gives the laptop's source exactly, minus the
  generated `aotgen_*.cpp`, which are optional (weak symbols; the AOT tier is off anyway).
- **libffi 3.8.2** (URL and SHA-256 in the same file), built with emsdk's `emconfigure`/`emmake`:
  `./configure --host=wasm32-unknown-emscripten --prefix=<repo>/deps/libffi-wasm --enable-static
  --disable-shared --disable-dependency-tracking --disable-builddir --disable-multi-os-directory
  --disable-raw-api --disable-docs`. The laptop's build ended up with `CFLAGS='-Wall -O2
  -pthread -fexceptions'` (`-pthread` matters: the JVM is linked with it).
- **lld for the host:** `deps/hostbin/ld.lld`, a link to `~/emsdk/upstream/bin/lld`.
- **Build:**

  ```bash
  ./build.sh host && ./build.sh configure && jit/install-hotspot.sh
  SNAP=1 ./build.sh make static-jdk-image
  ./package.sh snap-plain                 # out/snap-plain: java.js, java.wasm, jdk.bundle.gz
  ```

  On the laptop, with 8 cores: host 15 minutes, then the wasm JDK 14 minutes (with the AOT files). It took
  3 GB for the two build trees and 0.9 GB for the source. `JOBS` sets the number of jobs.

Then run step 1's checks on `out/snap-plain`, and `node bench/run.js out/release --vs out/snap-plain
--rounds 3`: the two should be about equal. That build is the **base** every track compares with; keep it.

After a change: only `jit/bytecode_jit.cpp` or `jit/jit_module.cpp` changed → `jit/install-hotspot.sh`, then
the make and package lines. A change in `jit/hotspot/` is copied into the JDK source by the same script.
Edit the files in this repository, not their copies.

## Step 3: find out what the programs pay for

Before you split the work, profile the programs that are furthest from C1 (JSON, serialization, threads,
XML, text, SHA-256) and write down, for each, which helpers and natives take the time. Tools:
`-Djit.names=true` (Java names in wasm profiles) with `node --cpu-prof`, and `-Djit.stats=true`, whose
counts `Module._jit_stats_text(top)` returns (the runner does not print them yet). Use the result to order the tracks below,
and drop any that no program would notice.

## Step 4: tracks, one agent each

Chosen to touch different things. Each agent gets one track, its files, and the numbers it is meant to move.

| Track | What | Mostly in | Should move |
|---|---|---|---|
| **A. Intrinsics** | JDK natives and small methods HotSpot does in place: `currentThread`, `identityHashCode`/`hashCode`, `Class.isInstance`, `Unsafe` reads, writes and compare-and-set, Math, bit counting, short `arraycopy` | `jit_resolved` (jit_zero.cpp), new cases in the translator | native-*, atomic, math, bit counting, arraycopy; threads, collections |
| **B. Calls** | The callee's frame built in the caller's code rather than in `jit_invoke_k`; interface calls and lambdas; **synchronized methods**, which are never compiled today | `jit_invoke_k`, `jit_enter`, `jit_run`; the translator's call sites | call-*, synchronized-method; nearly every program |
| **C. On-stack replacement** | A loop that is already running moves to compiled code | `jit_count`, `jit_compile`, the interpreter's back-edges | the "first run" columns, one-long-loop |
| **D. Allocation and locks** | `new` and small arrays in the thread's buffer; the uncontended lock of a `synchronized` block | `jit_op`'s cases, the translator's `new*` and `monitor*` | new-*, synchronized-block; garbage, JSON |
| **E. Correctness** | A generator of random Java methods run on HotSpot and on WjASM, with GCs, exceptions, threads and snapshots in the middle | `jit/test/` only | nothing: it finds what the others break |

A, B and D all meet in `jit/bytecode_jit.cpp` and `jit/hotspot/jit_zero.cpp`. So **first**, as lead, make one
small commit with no change in behaviour that gives each track a file or a clearly separate function of its
own there. B owns the shape of a frame and D owns monitors: a synchronized method needs both, so B uses D's
lock code instead of writing another.

Start with A, B, C and E if the machine can hold them; D next. Start fewer if it cannot: check `nproc`,
`free -g` and `df -h` first.

**Working in parallel on one machine**
- One git worktree per agent, on its own branch, each with **its own** `deps/jdksrc` and `build/wasm`: they
  are modified by a build, and a build tree holds the absolute path it was configured in (run `./build.sh
  configure` in each, and one full make). `build/host`, `browser-jvm` and the other `deps` do not change:
  `build.sh` copies files into `browser-jvm/port`, though, so give each worktree a copy of that one too.
- **One `java.wasm` link at a time** on the whole machine, it takes a lot of memory: put the make line behind
  `flock /tmp/wjasm-link`.
- **Timings need a quiet machine.** Checking answers can run any time, but a timing that decides something
  runs alone: behind an exclusive lock that builds also respect. Cloud machines are shared, so believe only
  the comparison of two engines inside one `bench/run.js … --vs …` command, never two separate runs.
- Tell each agent its track, its worktree, the rules above and the acceptance list below. It must report
  what it tried and dropped too. If the machine is too small to gain from this, tell the user, and ask
  before opening more cloud sessions.

## Accepting a change

For every optimisation, on its own branch:

1. `node bench/run.js <base> --vs <new> --rounds 5`: every answer HotSpot's, a gain beyond the noise (the
   `*`) on the workloads it was for, and no program slower beyond the noise without an explanation. An
   operation that gains while no program does is not worth its complexity.
2. The same engine with the switch off gives the base's times and the same answers.
3. `jit/test/jvm.sh <site>`, and again with `JIT_PROPS="-Daot.off=true -Djit.only="` (the JDK's own methods
   compiled too). New cases there for what the change does, including its failures: null, bounds, a throw,
   a class not initialised, a GC in the middle.
4. `jit/test/snap.sh <site>`: with a thread parked in the new code, if it can park there.
5. `jit/test/check.sh <classes>`: java.base (`jimage extract --include 'regex:/java.base/.*'` from the JDK)
   gives 61,977 methods translated, 0 rejected by V8. Report the size of the wasm too (112,465,292 bytes
   today): bigger code costs download and V8's time.
6. `snap/test-dylink/run.sh` and `snap/test-exit/run.sh`, if the snapshot runtime changed.

The lead merges accepted tracks into one branch, `jit/next`, one at a time, and runs the whole list again
after each: two correct changes can be wrong together. A fresh agent, given only the diff and the rules,
then reviews `jit/next`.

## Tried before

Read docs/jit.md for the measures. In short: a lower compile threshold makes starts slower and snapshots
bigger; the AOT tier makes the first launch slower than the JIT alone; turning off method handle
customisation does not help; and very large functions in `java.wasm` cost V8 up to 24 s in the background,
so look at the size of any helper you make bigger.

## What you cannot check

Android apps run on this engine through another repository, and their snapshots and GPU are on the laptop.
**Do not claim that they still work or are faster.** When `jit/next` is ready, the laptop session rebuilds
those snapshots from it, replays the recorded sessions and tests apps that nobody tuned for.

## Reporting to the user

Short, and in plain words: results first. Report after step 2 (baseline reproduced or not), after step 3
(which tracks and why), and after each accepted track. End with:

- the branch `jit/next`, pushed, and the commits in it, each with its switch;
- one table: base against `jit/next`, operations and programs, warm and first run, from a single command;
- what was tried and dropped, with the measure;
- what is left, in order of expected gain;
- docs/jit.md and bench/README.md updated with the same figures, and the machine they come from.
