// Compiles every module translate_all wrote ([u32 length][module] records): V8 validates each.
//   node validate.mjs <modules>
import { readFileSync } from 'node:fs';

const buf = readFileSync(process.argv[2]);
let p = 0, ok = 0, bad = 0;
const errors = new Map();
while (p < buf.length) {
  const len = buf.readUInt32LE(p);
  const bytes = buf.subarray(p + 4, p + 4 + len);
  p += 4 + len;
  try { new WebAssembly.Module(bytes); ok++; }
  catch (e) {
    bad++;
    const k = String(e.message).replace(/@\+\d+/g, '@+N').replace(/\d+/g, 'N');
    if (!errors.has(k)) errors.set(k, { count: 0, example: e.message });
    errors.get(k).count++;
  }
}
console.log(`${ok} modules compiled, ${bad} rejected`);
for (const [, v] of errors) console.log(`  ${v.count}x ${v.example}`);
process.exit(bad ? 1 : 0);
