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
  // The site the snapshot was taken on: the one whose SHA256SUMS hashes to the header's siteId
  // (snap/integrity.js). A snapshot restores only on its own java.wasm.
  const b = fs.readFileSync(snapFile).subarray(0, 1 << 20);
  const h = JSON.parse(b.toString("utf8", 8, 8 + b.readUInt32LE(4)));
  const { siteSums } = require("../snap/integrity.js");
  const sites = fs.readdirSync(path.join(ROOT, "out"), { withFileTypes: true }).filter((d) => d.isDirectory()).map((d) => path.join(ROOT, "out", d.name));
  const found = sites.filter((d) => fs.existsSync(path.join(d, "java.wasm")) && siteSums(d)?.id === h.siteId);
  if (!h.siteId || found.length === 0) throw new Error(`${snapFile}: no site in out/ has its siteId (${h.siteId}): package the site it was taken on`);
  return found[0];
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
  if (!fs.existsSync(from + ".br")) return [];
  // A copy that no longer decodes to its file is refused here, before a host serves it to every viewer
  // (this disk has damaged files after a clean write): compress it again (aot/compress-site.js).
  let same = false;
  try { same = require("zlib").brotliDecompressSync(fs.readFileSync(from + ".br")).equals(fs.readFileSync(from)); } catch { /* does not decode */ }
  if (!same) throw new Error(`${from}.br does not decode to ${from}: run node aot/compress-site.js ${from}`);
  place(from + ".br", to + ".br");
  return [to];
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
const pack = fs.readFileSync(path.resolve(filesArg));
const packed = JSON.parse(pack.toString("utf8", 8, 8 + pack.readUInt32LE(4)));
// Staged with another app's settings than the snapshot was taken with (local.env, APP, CLASSPATH_FILE,
// JVM_MOUNTS), the page would look for classes where there are none: only what the snapshot had already
// loaded would work. The files the snapshot read say where its app is.
const astray = packed.find((f) => !mounts.some((m) => f.path.startsWith(m + "/")));
if (astray) throw new Error(`${astray.path}: the snapshot reads it, and it is in none of the mounts (${mounts.join(", ")}): stage with the APP, CLASSPATH_FILE and JVM_MOUNTS the snapshot was taken with`);
const classpath = env.classpath().filter((e) => fs.existsSync(e));
const known = new Set(packed.map((f) => f.path));
const jars = []; // the classpath's jars the snapshot never opened: served like the packed ones, by range
const loose = []; // its files in directories (classes): small, so whole in the pack, no request for each
for (const e of classpath) {
  if (!mounts.some((m) => e.startsWith(m + "/"))) throw new Error(`${e}: on the classpath, in none of the mounts (${mounts.join(", ")})`);
  if (fs.statSync(e).isDirectory()) {
    wayDown(e);
    whole(e);
  } else if (!known.has(e)) {
    const dir = path.dirname(e), size = fs.statSync(e).size;
    wayDown(dir);
    const s = (stats[dir] ??= { dir: true, entries: [] });
    if (!s.entries.some((x) => x.name === path.basename(e))) s.entries.push({ name: path.basename(e), size });
    jars.push({ path: e, size });
  }
}
for (const e of classpath) {
  if (!fs.statSync(e).isDirectory()) continue;
  for (const [dir, s] of Object.entries(stats)) {
    if (dir !== e && !dir.startsWith(e + "/")) continue;
    for (const x of s.entries) if (!x.dir && !known.has(path.join(dir, x.name))) loose.push({ path: path.join(dir, x.name), size: x.size });
  }
}
fs.writeFileSync(path.join(out, "host.json"), JSON.stringify({ mounts, stats }));

// The pack (robo/pack-reads.js's format), the loose files added: a class the snapshot had not loaded
// (another screen, an island on its own) must be there, and a host may refuse names like A$B.class.
{
  const PG = 4096, added = loose.map((f) => ({ ...f, pages: Array.from({ length: Math.ceil(f.size / PG) }, (_, i) => i) }));
  const head = Buffer.from(JSON.stringify([...packed, ...added])), pre = Buffer.alloc(8);
  pre.write("FILS", 0);
  pre.writeUInt32LE(head.length, 4);
  const data = added.map((f) => { const b = Buffer.alloc(f.pages.length * PG); fs.readFileSync(f.path).copy(b); return b; });
  const dest = path.join(out, "snap/app.files");
  fs.rmSync(dest, { force: true });
  fs.writeFileSync(dest, Buffer.concat([pre, head, pack.subarray(8 + pack.readUInt32LE(4)), ...data]));
}

// The host files themselves, under host/: the pack has only the pages a replay read, and a class the
// replay never loaded (a tap on something it never touched, another screen) is read from these.
fs.rmSync(path.join(out, "host"), { recursive: true, force: true });
let hostBytes = 0;
for (const f of new Map([...packed, ...jars].map((f) => [f.path, f])).values()) {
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
console.log(`staged ${out} from ${path.relative(ROOT, site)}: ${(bytes / 1048576).toFixed(0)} MB on disk (hard links), ${packed.length + jars.length} host files linked and ${loose.length} class files packed (${(hostBytes / 1048576).toFixed(0)} MB), ${Object.keys(stats).length} directories listed in host.json, renderer ${renderer}`);
