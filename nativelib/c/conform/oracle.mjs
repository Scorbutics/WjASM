// Runs a static arm64 program inside unkernel and prints its stdout: the conformance oracle.
//   node --experimental-wasm-jspi nativelib/c/conform/oracle.mjs <arm64 binary> [--jit=0]
import { readFileSync, writeSync } from "node:fs";
import { createRequire } from "node:module";
import { join } from "node:path";

const S = new URL("../../..", import.meta.url).pathname;
const req = createRequire(join(S, "build/nativelib/unkernel/package.json"));
const { createKernel } = await import(req.resolve("unkernel"));
const args = process.argv.slice(2);
const jit = !args.includes("--jit=0");
const bin = readFileSync(args.find((a) => !a.startsWith("--")));
const vm = await createKernel({ memoryMiB: 256, jit, log: () => {} });
await vm.exec("sh", ["-c", "cat > /tmp/t && chmod +x /tmp/t"], { input: bin, user: "root" });
const r = await vm.exec("/tmp/t", [], { user: "root" });
// Synchronously: process.exit below would cut a pipe's pending asynchronous writes short.
const buf = Buffer.from(r.stdout);
for (let off = 0; off < buf.length; ) off += writeSync(1, buf, off);
if (r.exitCode !== 0) process.stderr.write(`exit ${r.exitCode}: ${r.stderr}\n`);
await vm.exec("poweroff", [], { user: "root" }).catch(() => {});
process.exit(r.exitCode);
