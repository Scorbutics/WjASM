// The merged groups (merge.cpp) instantiated: every function in the table at its index, nothing elsewhere.
//   node merge.mjs <merged.bin>
import { readFileSync } from 'node:fs';
const buf = readFileSync(process.argv[2]);
const env = { memory: new WebAssembly.Memory({ initial: 1, maximum: 65536, shared: true }), table: new WebAssembly.Table({ initial: 5, element: 'anyfunc' }) };
for (const n of ['poll', 'op', 'throw', 'handler', 'bail', 'fmod', 'resume', 'site_kind', 'leaf', 'invoke_k']) env[`jit_${n}`] = () => 0;
let p = 0, fns = 0, groups = 0, ms = 0, bad = 0; const want = new Set();
while (p < buf.length) {
  const len = buf.readUInt32LE(p), n = buf.readUInt32LE(p + 4); p += 8;
  const at = Array.from({ length: n }, (_, i) => buf.readInt32LE(p + 4 * i)); p += 4 * n;
  const top = Math.max(...at) + 1; if (env.table.length < top) env.table.grow(top - env.table.length);
  const t = performance.now();
  new WebAssembly.Instance(new WebAssembly.Module(buf.subarray(p, p + len)), { env });
  ms += performance.now() - t; p += len; groups++; fns += n;
  at.forEach((i) => want.add(i));
}
for (let i = 0; i < env.table.length; i++) if ((env.table.get(i) !== null) !== want.has(i)) bad++;
console.log(`${fns} functions from ${groups} merged modules in ${ms.toFixed(0)} ms, ${bad} table entries wrong`);
process.exit(bad || fns !== want.size || !fns ? 1 : 0);
