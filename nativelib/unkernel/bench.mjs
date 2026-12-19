// Path B's engine: graphics-path's shipped arm64 .so, loaded by the static arm64 harness
// (nativelib/harness), run inside unkernel's base system (busybox, no distro) under Node.
//   node --experimental-wasm-jspi nativelib/unkernel/bench.mjs <workload> <N> [runs] [--size=B] [--jit=0] [--mem=MiB] [--snap]
// workload conic|iter|all: graphics-path; kdf: PSDK's libepsakdf over a --size-byte input (default 1024).
// Prints one JSON line per run: boot, copy-in, harness output, exec() round trip; with --snap, the
// snapshot's encoded size, and the same workload after a restore.
// unkernel is resolved from build/nativelib/unkernel (npm install unkernel@0.3.0-261211-8c60aa6 there).
import { createRequire } from "node:module";
import { readFileSync, readdirSync } from "node:fs";
import { join } from "node:path";
import { performance } from "node:perf_hooks";

const S = new URL("../..", import.meta.url).pathname;
const req = createRequire(join(S, "build/nativelib/unkernel/package.json"));
const { createKernel, encodeSnapshot, decodeSnapshot } = await import(req.resolve("unkernel"));

const args = process.argv.slice(2);
const flag = (k, d) => (args.find((a) => a.startsWith(`--${k}=`)) ?? `=${d}`).split("=")[1];
const pos = args.filter((a) => !a.startsWith("--"));
const [workload = "all", n = "100000", runs = "1"] = pos;
const jit = flag("jit", "1") !== "0";
const memoryMiB = +flag("mem", "256");
const snap = args.includes("--snap");
const size = flag("size", "1024");

const gradle = join(process.env.HOME, ".gradle/caches/9.8.0/transforms");
const dir = readdirSync(gradle).map((d) => join(gradle, d, "transformed/graphics-path-1.1.0/jni/arm64-v8a"))
  .find((d) => { try { return readdirSync(d).length; } catch { return false; } });
const psdk = join(process.env.HOME, "dev/PSDK-android/app/build/intermediates/stripped_native_libs/release/stripReleaseDebugSymbols/out/lib/arm64-v8a");
const lib = readFileSync(process.env.LIB ?? (workload === "kdf" ? join(psdk, "libepsakdf.so") : join(dir, "libandroidx.graphics.path.so")));
const harness = readFileSync(process.env.HARNESS ?? join(S, "build/nativelib/harness/harness-arm64"));

async function put(vm, path, bytes) {
  const r = await vm.exec("sh", ["-c", `cat > ${path} && chmod +x ${path}`], { input: bytes, user: "root" });
  if (r.exitCode !== 0) throw new Error(`copy ${path}: ${r.stderr}`);
}

async function run(vm) {
  const r = await vm.exec("/tmp/harness", ["/tmp/lib.so", workload, n, ...(workload === "kdf" ? [size] : [])], { user: "root" });
  if (r.exitCode !== 0) throw new Error(`harness: ${r.exitCode} ${r.stderr}`);
  return r.stdout.trim().split("\n");
}

async function roundTrip(vm, k = 20) {
  const t = [];
  for (let i = 0; i < k; i++) {
    const t0 = performance.now();
    await vm.exec("true", [], { user: "root" });
    t.push(performance.now() - t0);
  }
  t.sort((a, b) => a - b);
  return +t[k >> 1].toFixed(3);
}

for (let i = 0; i < +runs; i++) {
  const out = { jit, memoryMiB };
  let t0 = performance.now();
  const vm = await createKernel({ memoryMiB, jit, log: () => {} });
  await vm.exec("true", [], { user: "root" });
  out.bootMs = +(performance.now() - t0).toFixed(1);
  t0 = performance.now();
  await put(vm, "/tmp/harness", harness);
  await put(vm, "/tmp/lib.so", lib);
  out.copyMs = +(performance.now() - t0).toFixed(1);
  t0 = performance.now();
  out.result = await run(vm);
  out.runMs = +(performance.now() - t0).toFixed(1);
  out.execRoundTripMs = await roundTrip(vm);
  if (snap) {
    t0 = performance.now();
    const s = await vm.snapshot({ stop: true });
    const enc = encodeSnapshot(s);
    out.snapshotMs = +(performance.now() - t0).toFixed(1);
    out.snapshotBytes = enc.length;
    t0 = performance.now();
    const vm2 = await createKernel({ restore: decodeSnapshot(enc), jit, log: () => {} });
    await vm2.exec("true", [], { user: "root" });
    out.restoreMs = +(performance.now() - t0).toFixed(1);
    out.afterRestore = await run(vm2);
    await vm2.exec("poweroff", [], { user: "root" }).catch(() => {});
    vm2.stop?.();
  } else {
    await vm.exec("poweroff", [], { user: "root" }).catch(() => {});
    vm.stop?.();
  }
  console.log(JSON.stringify(out));
}
process.exit(0);
