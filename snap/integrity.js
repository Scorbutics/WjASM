// Integrity of what a restore reads: a site's files and a snapshot.
//
// Why: on this machine, files written while the disk was full read back fine from the page cache and
// corrupt from disk once evicted, with no I/O error and no mtime change. A restore then traps at random
// (BootstrapMethodError, "null function or function signature mismatch", out-of-bounds). So:
//   - package.sh writes <site>/SHA256SUMS (java.js, java.wasm, jdk.bundle.gz) and reads it back cold;
//   - a snapshot ends with a trailer "SUMS" + sha256 of every byte before it, and its header names the
//     site it was taken on (siteId: the hash of SHA256SUMS), so a restore on a rebuilt site is refused;
//   - jvm-node.js and serve.js check both before anything runs (SNAP_CHECK=0 skips).
"use strict";
const fs = require("fs");
const path = require("path");
const crypto = require("crypto");

const sha256 = (buf) => crypto.createHash("sha256").update(buf).digest("hex");

function siteSums(site) {
  const f = path.join(site, "SHA256SUMS");
  if (!fs.existsSync(f)) return null;
  const text = fs.readFileSync(f, "utf8");
  const sums = new Map();
  for (const line of text.split("\n")) {
    const m = /^([0-9a-f]{64}) [ *](.+)$/.exec(line.trim());
    if (m) sums.set(m[2], m[1]);
  }
  return { id: sha256(text).slice(0, 16), sums };
}

// Throws when <site>/<name> is listed in SHA256SUMS and buf does not match it.
function checkSiteFile(site, name, buf, sums = siteSums(site)) {
  if (!sums || !sums.sums.has(name)) return false;
  if (sha256(buf) !== sums.sums.get(name)) {
    throw new Error(`${path.join(site, name)} does not match ${path.join(site, "SHA256SUMS")}: the file is damaged on disk; rebuild the site (package.sh)`);
  }
  return true;
}

const TRAILER = 36; // "SUMS" + 32-byte sha256

// buf: a whole snapshot file. Returns the length of its body (without the trailer); throws if the
// trailer does not match. A snapshot written before trailers existed has none: its body is all of it.
function checkSnapshot(buf, file, bodyLength) {
  if (bodyLength === buf.length) return { length: buf.length, verified: false };
  if (bodyLength + TRAILER !== buf.length || buf.toString("latin1", bodyLength, bodyLength + 4) !== "SUMS") {
    throw new Error(`${file}: ${buf.length} bytes where its header announces ${bodyLength} (+${TRAILER} trailer): truncated or damaged`);
  }
  const want = buf.subarray(bodyLength + 4).toString("hex");
  if (sha256(buf.subarray(0, bodyLength)) !== want) throw new Error(`${file} is damaged on disk (checksum mismatch): take it again`);
  return { length: bodyLength, verified: true };
}

// For the server: is this file, as it is on disk now, intact? Cached by size + mtime.
const cache = new Map();
function checkServedFile(file) {
  const st = fs.statSync(file);
  const key = `${file}:${st.size}:${st.mtimeMs}`;
  if (cache.has(key)) return cache.get(key);
  let error = null;
  try {
    const name = path.basename(file), site = path.dirname(file);
    const sums = siteSums(site);
    if (sums && sums.sums.has(name)) checkSiteFile(site, name, fs.readFileSync(file), sums);
    else if (file.endsWith(".snap")) {
      const buf = fs.readFileSync(file);
      const len = buf.readUInt32LE(4);
      const header = JSON.parse(buf.toString("utf8", 8, 8 + len));
      checkSnapshot(buf, file, 8 + len + header.pages.length * 65536);
    }
  } catch (e) { error = e.message; }
  cache.set(key, error);
  return error;
}

module.exports = { sha256, siteSums, checkSiteFile, checkSnapshot, checkServedFile, TRAILER };
