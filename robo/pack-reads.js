#!/usr/bin/env node
// The host files a restored renderer needs, for a browser that cannot mount them: every file the
// restore read (JVM_READS of snap/jvm-node.js) with only the 4 KB pages it read, plus every file the
// snapshot's open descriptors name (their size, no data unless read). The page creates each file at
// its full size, zero except those pages: a read anywhere else gets zeros, so the pages must come
// from a run of the same snapshot with the same requests.
//   node robo/pack-reads.js <reads.json> <snapshot> <out.files>
// Format: "FILS" u32 headerLength, header JSON [{path, size, pages:[n,…]}], then the pages in order.
"use strict";
const fs = require("fs");
const PG = 4096;
const [readsFile, snapFile, outFile] = process.argv.slice(2);
const reads = JSON.parse(fs.readFileSync(readsFile, "utf8"));
const snap = fs.readFileSync(snapFile);
const header = JSON.parse(snap.toString("utf8", 8, 8 + snap.readUInt32LE(4)));
const byPath = new Map(reads.map((f) => [f.path, f]));
// Only host files: a descriptor on /jdk (the bundle) or /dev (Emscripten's devices) is the runtime's own,
// even where the host has a file of the same name (/dev/urandom).
const roots = (process.env.JVM_MOUNTS || "/mnt/dev/motu,/mnt/dev/motu-wasm-jvm," + require("os").homedir()).split(",").filter(Boolean);
for (const s of header.js.streams) {
  if (byPath.has(s.path) || !roots.some((r) => s.path.startsWith(r + "/")) || !fs.existsSync(s.path)) continue;
  byPath.set(s.path, { path: s.path, size: fs.statSync(s.path).size, pages: [] });
}
const files = [...byPath.values()];
const chunks = [];
for (const f of files) {
  const fd = fs.openSync(f.path, "r");
  for (const pg of f.pages) {
    const b = Buffer.alloc(PG);
    fs.readSync(fd, b, 0, PG, pg * PG);
    chunks.push(b);
  }
  fs.closeSync(fd);
}
const head = Buffer.from(JSON.stringify(files));
const pre = Buffer.alloc(8);
pre.write("FILS", 0);
pre.writeUInt32LE(head.length, 4);
fs.writeFileSync(outFile, Buffer.concat([pre, head, ...chunks]));
console.log(`${files.length} files (${files.filter((f) => !f.pages.length).length} with no pages read), ${(chunks.length * PG / 1048576).toFixed(1)} MB of pages -> ${outFile}`);
