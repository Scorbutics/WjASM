#!/usr/bin/env node
// A renderer a lagoon can PUBLISH: one directory holding the page, the runtime, a snapshot and the
// host files that snapshot reads, at the relative paths the page uses — so any static host serves it.
//   node tools/stage-web.js <out dir> <snapshot> <files pack>
//
//   motu-web.json          what motu publishes (motu lagoon publish --native-web <out dir>): the
//                          renderer page, the file that needs its own isolation, the brotli copies
//   snap/web/…             the page (snap-web.js, `&bridge` answers the lagoon)
//   browser-jvm/web/…      the JDK host it loads
//   site/…                 java.wasm, java.js, the JDK bundle (+ .br copies)
//   snap/app.snap, .files  the snapshot (+ .br) and its host-file pack
//   host.json              what the page asked /host-mounts and /host-stat/ for, answered ahead
//   host/<absolute path>   every host file the snapshot may read (symbolic links: motu publishes
//                          what they point at); the page reads the 4 KB pages its pack lacks from
//                          here, by byte range, as it reads them from serve.js's /host/
//
// Files are hard links into out/ where they can be (same disk), copies otherwise.
"use strict";
const fs = require("fs");
const path = require("path");
const env = require("./env.js");

const [outArg, snapArg, filesArg] = process.argv.slice(2);
if (!outArg || !snapArg || !filesArg) {
  console.error("usage: node tools/stage-web.js <out dir> <snapshot> <files pack>");
  process.exit(2);
}
const ROOT = env.ROOT;
const out = path.resolve(outArg);
const snapFile = path.resolve(snapArg);
const site = (() => {
  // The site the snapshot was taken on: its header names it (snap/integrity.js), else out/snap-q.
  const b = fs.readFileSync(snapFile).subarray(0, 1 << 20);
  const h = JSON.parse(b.toString("utf8", 8, 8 + b.readUInt32LE(4)));
  const dir = h.site ? path.resolve(ROOT, h.site) : path.join(ROOT, "out/snap-q");
  return fs.existsSync(path.join(dir, "java.wasm")) ? dir : path.join(ROOT, "out/snap-q");
})();

const place = (from, to) => {
  const dest = path.join(out, to);
  fs.mkdirSync(path.dirname(dest), { recursive: true });
  fs.rmSync(dest, { force: true });
  try { fs.linkSync(from, dest); } catch { fs.copyFileSync(from, dest); }
};
// A file and its brotli copy when there is one (aot/compress-site.js writes them).
const withBr = (from, to) => {
  place(from, to);
  if (fs.existsSync(from + ".br")) { place(from + ".br", to + ".br"); return [to]; }
  return [];
};

fs.mkdirSync(out, { recursive: true });
const encoded = [];
for (const f of ["index.html", "snap-web.js"]) place(path.join(ROOT, "snap/web", f), `snap/web/${f}`);
place(path.join(ROOT, "snap/frames-device.js"), "snap/frames-device.js");
place(path.join(ROOT, "browser-jvm/web/jvm-host.js"), "browser-jvm/web/jvm-host.js");
for (const f of ["java.wasm", "java.js"]) encoded.push(...withBr(path.join(site, f), `site/${f}`));
place(path.join(site, "jdk.bundle.gz"), "site/jdk.bundle.gz");
if (fs.existsSync(path.join(site, "SHA256SUMS"))) place(path.join(site, "SHA256SUMS"), "site/SHA256SUMS");
encoded.push(...withBr(snapFile, "snap/app.snap"));
place(path.resolve(filesArg), "snap/app.files");

// host.json: the mounts, and a listing of every directory the JVM may look into that the pack does not
// create: the classpath's directories, whole, and the way down to each from its mount (only the next
// directory on the way: nothing else of the machine is listed).
const mounts = env.mounts();
const stats = {};
const listing = (dir) => {
  const entries = [];
  for (const d of fs.readdirSync(dir, { withFileTypes: true })) {
    try {
      const s = fs.statSync(path.join(dir, d.name));
      entries.push(s.isDirectory() ? { name: d.name, dir: true } : { name: d.name, size: s.size });
    } catch { /* a dangling link: not listed */ }
  }
  return entries;
};
const whole = (dir) => {
  stats[dir] = { dir: true, entries: listing(dir) };
  for (const e of stats[dir].entries) if (e.dir) whole(path.join(dir, e.name));
};
const wayDown = (dir) => {
  const mount = mounts.find((m) => dir.startsWith(m + "/"));
  if (!mount) return;
  let at = mount;
  for (const part of dir.slice(mount.length + 1).split("/")) {
    const s = (stats[at] ??= { dir: true, entries: [] });
    if (!s.entries.some((e) => e.name === part)) s.entries.push({ name: part, dir: true });
    at = path.join(at, part);
  }
};
for (const e of env.classpath()) {
  if (!fs.existsSync(e) || !fs.statSync(e).isDirectory()) continue;
  wayDown(e);
  whole(e);
}
fs.writeFileSync(path.join(out, "host.json"), JSON.stringify({ mounts, stats }));

// The host files themselves, under host/: the pack has only the pages a replay read, and a class the
// replay never loaded (a tap on something it never touched) is read from these.
const pack = fs.readFileSync(path.resolve(filesArg));
const packed = JSON.parse(pack.toString("utf8", 8, 8 + pack.readUInt32LE(4)));
fs.rmSync(path.join(out, "host"), { recursive: true, force: true });
let hostBytes = 0;
for (const f of packed) {
  if (!fs.existsSync(f.path)) throw new Error(`${f.path}: in the pack, not on this machine`);
  const dest = path.join(out, "host", f.path);
  fs.mkdirSync(path.dirname(dest), { recursive: true });
  fs.symlinkSync(fs.realpathSync(f.path), dest);
  hostBytes += fs.statSync(f.path).size;
}

const renderer = "snap/web/index.html?mode=restore&site=../../site&snap=../app.snap&files=../app.files&hoststat=../../host.json&host=../../host&bridge";
fs.writeFileSync(path.join(out, "motu-web.json"), JSON.stringify({
  motu: "native-web-tree/1",
  renderer,
  // The page runs threads (SharedArrayBuffer): it isolates itself, inside a lagoon that is not isolated.
  isolate: ["snap/web/index.html"],
  // Served with Content-Encoding: br from these .br copies.
  encoded,
  credit: { text: "WjASM: OpenJDK in WebAssembly", href: "https://github.com/Scorbutics/WjASM" },
}, null, 2) + "\n");

let bytes = 0;
const walk = (d) => { for (const e of fs.readdirSync(d, { withFileTypes: true })) { const p = path.join(d, e.name); if (e.isDirectory()) walk(p); else bytes += fs.statSync(p).size; } };
walk(out);
console.log(`staged ${out}: ${(bytes / 1048576).toFixed(0)} MB on disk (hard links), ${packed.length} host files linked (${(hostBytes / 1048576).toFixed(0)} MB), ${Object.keys(stats).length} directories listed in host.json, renderer ${renderer}`);
