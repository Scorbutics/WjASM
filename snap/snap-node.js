#!/usr/bin/env node
// Drives a snap-enabled Emscripten build under Node.
//   snap-node.js run      <factory.js> [args...]
//   snap-node.js snapshot <factory.js> <file> [args...]   exit once written
//   snap-node.js restore  <factory.js> <file>
// File: "SNAP" u32 headerLength, header JSON, then the memory bytes.
"use strict";
const fs = require("fs");
const path = require("path");

function writeSnapshot(file, memory, extra) {
  const t0 = performance.now();
  const bytes = new Uint8Array(memory.buffer.byteLength);
  bytes.set(new Uint8Array(memory.buffer));
  const header = Buffer.from(JSON.stringify({ byteLength: bytes.length, ...extra }));
  const head = Buffer.alloc(8);
  head.write("SNAP", 0);
  head.writeUInt32LE(header.length, 4);
  fs.writeFileSync(file, Buffer.concat([head, header, bytes]));
  return { ms: performance.now() - t0, bytes: bytes.length };
}

function readSnapshot(file) {
  const buf = fs.readFileSync(file);
  if (buf.toString("latin1", 0, 4) !== "SNAP") throw new Error("not a snapshot");
  const len = buf.readUInt32LE(4);
  const header = JSON.parse(buf.toString("utf8", 8, 8 + len));
  return { header, bytes: buf.subarray(8 + len) };
}

async function main() {
  const [mode, factoryPath, ...rest] = process.argv.slice(2);
  const factory = require(path.resolve(factoryPath));
  const t0 = performance.now();
  const Module = { print: (s) => console.log(s), printErr: (s) => console.error(s) };

  if (mode === "run") {
    Module.arguments = rest;
    await factory(Module);
    return;
  }
  if (mode === "snapshot") {
    const [file, ...args] = rest;
    Module.arguments = args;
    Module.onSnapshot = () => {
      const r = writeSnapshot(file, Module.wasmMemory, {});
      console.error(`snapshot: ${(r.bytes / 1048576).toFixed(1)} MB written in ${r.ms.toFixed(0)} ms`);
      if (process.env.SNAP_CONTINUE) Module.snapContinue();
      else process.exit(0);
    };
    await factory(Module);
    return;
  }
  if (mode === "restore") {
    const [file] = rest;
    const { header, bytes } = readSnapshot(file);
    const pages = header.byteLength / 65536;
    // The module's declared maximum; a larger one is rejected at link.
    const wasmBytes = fs.readFileSync(path.resolve(factoryPath).replace(/\.js$/, ".wasm"));
    const wasmModule = new WebAssembly.Module(wasmBytes);
    Module.noInitialRun = true;
    Module.instantiateWasm = (imports, done) => {
      // The runtime always makes its own memory: fill that one, before the
      // instance exists, so nothing runs on fresh memory.
      const memory = Object.values(imports).flatMap((m) => Object.values(m)).find((v) => v instanceof WebAssembly.Memory);
      const grow = pages - memory.buffer.byteLength / 65536;
      if (grow > 0) memory.grow(grow);
      new Uint8Array(memory.buffer).set(bytes);
      WebAssembly.instantiate(wasmModule, imports).then((instance) => {
        const exports = Object.assign({}, instance.exports, {
          __wasm_call_ctors: () => Module.snapRestoreRuntime(),
        });
        done({ exports }, wasmModule);
      });
      return {};
    };
    Module.onRuntimeInitialized = () => {
      const n = Module.snapResumeThreads();
      console.error(`restore: ${n} threads resumed, ${(performance.now() - t0).toFixed(0)} ms after start`);
    };
    await factory(Module);
    return;
  }
  console.error("usage: snap-node.js run|snapshot|restore <factory.js> ...");
  process.exit(2);
}
main().catch((e) => { console.error(e); process.exit(1); });
