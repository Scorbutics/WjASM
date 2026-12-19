// Runs a static arm64 program inside unkernel and prints its stdout: the conformance oracle.
//   node --experimental-wasm-jspi nativelib/c/conform/oracle.mjs <arm64 binary> [--jit=0] [--mem=MiB]
//        [--put=HOST:GUEST]... [--get=GUEST:HOST]... [-- ARGUMENT...]     files copied in before and out after
import { readFileSync, writeFileSync, writeSync } from "node:fs";
import { createRequire } from "node:module";
import { join } from "node:path";

const S = new URL("../../..", import.meta.url).pathname;
const req = createRequire(join(S, "build/nativelib/unkernel/package.json"));
const { createKernel } = await import(req.resolve("unkernel"));
const all = process.argv.slice(2);
const dd = all.indexOf("--");
const args = dd < 0 ? all : all.slice(0, dd), passed = dd < 0 ? [] : all.slice(dd + 1);
const options = (name) => args.filter((a) => a.startsWith(name)).map((a) => a.slice(name.length));
const jit = !args.includes("--jit=0");
const bin = readFileSync(args.find((a) => !a.startsWith("--")));
const vm = await createKernel({ memoryMiB: Number(options("--mem=")[0] ?? 256), jit, log: () => {} });
await vm.exec("sh", ["-c", "cat > /tmp/t && chmod +x /tmp/t"], { input: bin, user: "root" });
for (const p of options("--put=")) {
  const at = p.lastIndexOf(":");
  const w = await vm.exec("sh", ["-c", 'cat > "$0"', p.slice(at + 1)], { input: readFileSync(p.slice(0, at)), user: "root" });
  if (w.exitCode !== 0) throw new Error(`cannot copy ${p}: ${w.stderr}`);
}
const r = await vm.exec("/tmp/t", passed, { user: "root" });
// Synchronously: process.exit below would cut a pipe's pending asynchronous writes short.
const buf = Buffer.from(r.stdout);
for (let off = 0; off < buf.length; ) off += writeSync(1, buf, off);
if (r.exitCode !== 0) process.stderr.write(`exit ${r.exitCode}: ${r.stderr}\n`);
for (const p of r.exitCode === 0 ? options("--get=") : []) {
  const at = p.indexOf(":");
  const f = await vm.exec("base64", [p.slice(0, at)], { user: "root" });
  if (f.exitCode !== 0) throw new Error(`cannot copy ${p}: ${f.stderr}`);
  writeFileSync(p.slice(at + 1), Buffer.from(Buffer.from(f.stdout).toString("latin1"), "base64"));
}
await vm.exec("poweroff", [], { user: "root" }).catch(() => {});
process.exit(r.exitCode);
