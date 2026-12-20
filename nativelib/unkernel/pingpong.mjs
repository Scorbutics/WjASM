// Round trip host -> guest -> host through shared memory (see pingpong.c), the kernel in a worker with
// 2 CPUs so the guest spins on one while the host waits.   node --experimental-wasm-jspi pingpong.mjs [N]
// Its binary was built by nativelib/harness/build.sh, removed since (in git history).
import { createRequire } from "node:module";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { performance } from "node:perf_hooks";
const S = new URL("../..", import.meta.url).pathname;
const req = createRequire(join(S, "build/nativelib/unkernel/package.json"));
const { createKernel } = await import(req.resolve("unkernel"));
const N = +(process.argv[2] ?? 20000);
const vm = await createKernel({ worker: true, cpus: 2, shm: true, memoryMiB: 256, log: () => {} });
await vm.exec("sh", ["-c", "cat > /tmp/pp && chmod +x /tmp/pp"], { input: readFileSync(join(S, "build/nativelib/harness/pingpong-arm64")), user: "root" });
const f = await vm.shm.create("pp", 4096);
if (!vm.shm.inPlace) throw new Error("shm not in place");
const sp = vm.spawn("/tmp/pp", ["/dev/shm/pp"], { pty: false, user: "root" });
const view = () => { const v = f.views(); return new Int32Array(v[0].buffer, v[0].byteOffset, 2); };
let w = view();
const t0w = performance.now();
while (Atomics.load(w, 1) !== 1) { if (performance.now() - t0w > 20000) throw new Error("guest not ready"); await new Promise((r) => setTimeout(r, 1)); w = view(); }
const lat = [];
let seq = 1;
for (let i = 0; i < N; i++) {
  const t0 = performance.now();
  Atomics.store(w, 0, seq);
  while (Atomics.load(w, 0) !== seq + 1) {}
  lat.push(performance.now() - t0);
  seq += 2;
}
Atomics.store(w, 0, -1);
lat.sort((a, b) => a - b);
console.log(JSON.stringify({ N, medianUs: +(lat[N >> 1] * 1000).toFixed(2), p90Us: +(lat[Math.floor(N * 0.9)] * 1000).toFixed(2) }));
process.exit(0);
