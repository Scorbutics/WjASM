#!/usr/bin/env node
// What a first visit downloads, compressed as a server would send it (Content-Encoding), and what each
// encoding costs to decode. Writes <file>.br / <file>.zst / <file>.gz beside each file (served by
// snap/web/serve.js when the browser accepts them) and prints a table.
//   node aot/compress-site.js <file>...      env ENC=br,zst,gz (default all) KEEP=br (which to keep on disk; default all)
"use strict";
const fs = require("fs");
const zlib = require("zlib");

const encs = (process.env.ENC || "br,zst,gz").split(",");
const keep = new Set((process.env.KEEP || "br,zst,gz").split(","));
const MB = (n) => (n / 1048576).toFixed(1);
const codec = {
  // Brotli quality 9 with a 16 MB window: quality 11 takes minutes per 100 MB for a few % more.
  br: {
    enc: (b) => zlib.brotliCompressSync(b, { params: { [zlib.constants.BROTLI_PARAM_QUALITY]: 9, [zlib.constants.BROTLI_PARAM_LGWIN]: 24, [zlib.constants.BROTLI_PARAM_SIZE_HINT]: b.length } }),
    dec: (b) => zlib.brotliDecompressSync(b),
  },
  zst: {
    enc: (b) => zlib.zstdCompressSync(b, { params: { [zlib.constants.ZSTD_c_compressionLevel]: 15 } }),
    dec: (b) => zlib.zstdDecompressSync(b),
  },
  gz: { enc: (b) => zlib.gzipSync(b, { level: 9 }), dec: (b) => zlib.gunzipSync(b) },
};
const rows = [];
for (const file of process.argv.slice(2)) {
  const raw = fs.readFileSync(file);
  const row = { file, raw: raw.length };
  for (const e of encs) {
    let t = performance.now();
    const c = codec[e].enc(raw);
    row[e] = c.length;
    row[e + "EncS"] = +((performance.now() - t) / 1000).toFixed(1);
    t = performance.now();
    const d = codec[e].dec(c);
    row[e + "DecMs"] = Math.round(performance.now() - t);
    if (!d.equals(raw)) throw new Error(`${e} round trip of ${file} differs`);
    if (keep.has(e)) {
      // Written beside, flushed, read back and renamed: this disk has damaged files after a clean write.
      const part = `${file}.${e}.part`, fd = fs.openSync(part, "w");
      fs.writeSync(fd, c); fs.fsyncSync(fd); fs.closeSync(fd);
      if (!fs.readFileSync(part).equals(c)) throw new Error(`${part}: read back differs from what was written`);
      fs.renameSync(part, `${file}.${e}`);
    }
  }
  rows.push(row);
  console.log(JSON.stringify(row));
}
const sum = (k) => rows.reduce((s, r) => s + (r[k] || 0), 0);
console.log(`\n| file | raw MB | ${encs.map((e) => `${e} MB (decode ms)`).join(" | ")} |`);
console.log(`| :-- | --: | ${encs.map(() => "--:").join(" | ")} |`);
for (const r of rows) console.log(`| ${r.file.split("/").pop()} | ${MB(r.raw)} | ${encs.map((e) => `${MB(r[e])} (${r[e + "DecMs"]})`).join(" | ")} |`);
console.log(`| total | ${MB(sum("raw"))} | ${encs.map((e) => `${MB(sum(e))} (${sum(e + "DecMs")})`).join(" | ")} |`);
