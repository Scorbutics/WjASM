#!/usr/bin/env node
// Runs the wasm JDK under Node like browser-jvm's run-node.js, and can
// snapshot it (when Java calls Snap.take()) or restore a snapshot.
//   jvm-node.js run      <site> <cwd> java-args...
//   jvm-node.js snapshot <site> <cwd> <file> java-args...
//   jvm-node.js restore  <site> <cwd> <file>
// <cwd> is a host directory mounted at /work/host, the working directory.
//
// Besides linear memory, a snapshot holds what Emscripten keeps in JS: the
// open file descriptors (path, flags, position) and the files written
// under /work and /tmp (not the mounted host directory).
"use strict";
const fs = require("fs");
const path = require("path");
const zlib = require("zlib");
const { parseBundle } = require("../browser-jvm/web/jvm-host.js");
const integrity = require("./integrity.js");
const VERIFY = process.env.SNAP_CHECK !== "0"; // SNAP_CHECK=0: skip the integrity checks (snap/integrity.js)

const JAVA_HOME = "/jdk", WORK = "/work";
const T0 = performance.now();
const ms = () => (performance.now() - T0).toFixed(0);

function mkdirp(FS, p) {
  let at = "";
  for (const part of p.split("/").filter(Boolean)) {
    at += "/" + part;
    if (!FS.analyzePath(at).exists) FS.mkdir(at);
  }
}

function writeTree(FS, dir, files) {
  for (const [rel, data] of files) {
    const p = dir + "/" + rel;
    mkdirp(FS, p.slice(0, p.lastIndexOf("/")));
    FS.writeFile(p, data, { canOwn: true });
  }
}

function readTree(FS, dir, skip) {
  const files = [];
  (function walk(p, rel) {
    if (!FS.analyzePath(p).exists) return;
    for (const name of FS.readdir(p)) {
      if (name === "." || name === "..") continue;
      const full = p + "/" + name, sub = rel ? rel + "/" + name : name;
      if (skip && full === skip) continue;
      const mode = FS.stat(full).mode;
      if (FS.isDir(mode)) walk(full, sub);
      else if (FS.isFile(mode)) files.push([sub, FS.readFile(full)]);
    }
  })(dir, "");
  return files;
}

function loadSite(site) {
  const t = performance.now();
  const gz = fs.readFileSync(path.join(site, "jdk.bundle.gz"));
  const sums = integrity.siteSums(site);
  if (VERIFY && sums) {
    integrity.checkSiteFile(site, "jdk.bundle.gz", gz, sums);
    integrity.checkSiteFile(site, "java.wasm", fs.readFileSync(path.join(site, "java.wasm")), sums);
    integrity.checkSiteFile(site, "java.js", fs.readFileSync(path.join(site, "java.js")), sums);
    console.error(`[jvm-node] site verified (${sums.id}) in ${(performance.now() - t).toFixed(0)} ms`);
  } else if (!sums) console.error(`[jvm-node] ${site} has no SHA256SUMS: not verified`);
  const bundle = zlib.gunzipSync(gz);
  return {
    siteId: sums ? sums.id : null,
    jdk: parseBundle(bundle.buffer.slice(bundle.byteOffset, bundle.byteOffset + bundle.byteLength)),
    factory: require(path.resolve(site, "java.js")),
    wasmFile: path.resolve(site, "java.wasm"),
  };
}

// The JS-side state a snapshot needs, read on the runtime thread.
function captureJsState(Module) {
  const FS = Module.FS;
  const streams = [];
  for (const s of FS.streams) {
    if (!s || s.fd <= 2) continue;
    let st = hostFile(s.path) ? FS.stat(s.path) : null;
    if (st && !FS.isFile(st.mode)) st = null; // devices (/dev/urandom): nothing to compare
    streams.push({ fd: s.fd, path: s.path, flags: s.flags, position: s.position, size: st ? st.size : undefined, mtime: st ? +st.mtime : undefined });
  }
  const enc = (files) => files.map(([p, d]) => [p, Buffer.from(d).toString("base64")]);
  return {
    streams,
    work: enc(readTree(FS, WORK, WORK + "/host")),
    tmp: enc(readTree(FS, "/tmp")),
    cwd: FS.cwd(),
  };
}

// A host file (a mounted directory: jars, fonts, the app) that the snapshot holds open. The JVM keeps
// its own view of it in memory (a jar's central directory, offsets), so it must not have changed.
const hostFile = (p) => !p.startsWith("/tmp/") && !p.startsWith(JAVA_HOME + "/") && (!p.startsWith(WORK + "/") || p.startsWith(WORK + "/host/"));

function restoreJsState(Module, js) {
  const FS = Module.FS;
  const changed = [];
  for (const { path: p, size, mtime } of js.streams) {
    if (size === undefined) continue;
    let st = null;
    try { st = FS.stat(p); } catch { /* gone */ }
    if (!st || st.size !== size || +st.mtime !== mtime) changed.push(`${p} (${st ? `${st.size} bytes, ${new Date(+st.mtime).toISOString()}` : "missing"}; was ${size} bytes, ${new Date(mtime).toISOString()})`);
  }
  if (changed.length && process.env.SNAP_CHECK !== "0") {
    throw new Error(`host files the snapshot holds open have changed since it was taken: take it again\n  ${changed.join("\n  ")}`);
  }
  const dec = (files) => files.map(([p, b]) => [p, new Uint8Array(Buffer.from(b, "base64"))]);
  writeTree(FS, WORK, dec(js.work));
  writeTree(FS, "/tmp", dec(js.tmp));
  for (const { fd, path: p, flags, position } of js.streams) {
    // Same file, same descriptor number, same offset.
    const s = FS.open(p, flags & ~(0o100 | 0o1000)); // without O_CREAT, O_TRUNC
    if (s.fd !== fd) {
      FS.closeStream(s.fd);
      s.fd = fd;
      FS.streams[fd] = s;
    }
    s.position = position;
  }
  FS.chdir(js.cwd);
}

// Sparse: linear memory is mostly zero pages (HotSpot's reservations are
// real allocations here), so only non-zero 64 KB pages are stored.
//   "SNAP" u32 headerLength, header JSON (padded to 8 bytes), then the pages listed in it.
const PAGE = 65536;
const ZERO_PAGE = Buffer.alloc(PAGE);

function writeSnapshot(file, memory, js, siteId) {
  const t = performance.now();
  const mem = new Uint8Array(memory.buffer);
  // memcmp against a zero page: a JS word loop over 3.8 GB takes seconds.
  const all = Buffer.from(memory.buffer);
  const pages = [];
  for (let p = 0; p < mem.length / PAGE; p++) {
    if (!all.subarray(p * PAGE, (p + 1) * PAGE).equals(ZERO_PAGE)) pages.push(p);
  }
  const scanMs = performance.now() - t;
  // Spaces after the JSON, so that the pages start on a multiple of 8 bytes: V8 copies into shared memory by
  // words only from an aligned source, else byte by byte (the page's restore: 0.29 s instead of 0.15).
  const json = Buffer.from(JSON.stringify({ byteLength: mem.length, pages, siteId, js }));
  const header = Buffer.concat([json, Buffer.alloc(-json.length & 7, " ")]);
  const head = Buffer.alloc(8);
  head.write("SNAP", 0);
  head.writeUInt32LE(header.length, 4);
  // Written beside, then renamed: a snapshot cut short (disk full, a kill) never replaces a good one.
  const tmp = file + ".part";
  const fd = fs.openSync(tmp, "w");
  const hash = require("crypto").createHash("sha256");
  const put = (b) => { hash.update(b); fs.writeSync(fd, b); };
  put(head);
  put(header);
  for (const p of pages) put(mem.subarray(p * PAGE, (p + 1) * PAGE));
  fs.writeSync(fd, Buffer.concat([Buffer.from("SUMS"), hash.digest()]));
  fs.fsyncSync(fd);
  fs.closeSync(fd);
  fs.renameSync(tmp, file);
  return { ms: performance.now() - t, scanMs, bytes: mem.length, stored: pages.length * PAGE };
}

function readSnapshot(file, siteId) {
  const t = performance.now();
  const buf = fs.readFileSync(file);
  if (buf.toString("latin1", 0, 4) !== "SNAP") throw new Error("not a snapshot");
  const len = buf.readUInt32LE(4);
  const header = JSON.parse(buf.toString("utf8", 8, 8 + len));
  const body = 8 + len + header.pages.length * PAGE;
  if (VERIFY) {
    const r = integrity.checkSnapshot(buf, file, body);
    console.error(`[jvm-node] snapshot ${r.verified ? "verified" : "has no checksum: not verified"} in ${(performance.now() - t).toFixed(0)} ms`);
    if (header.siteId && siteId && header.siteId !== siteId) {
      throw new Error(`${file} was taken on site ${header.siteId}, this site is ${siteId}: take the snapshot again on this build`);
    }
  }
  return { header, data: buf.subarray(8 + len, body) };
}

// Debug: does the file hold exactly the memory as it is now (threads still
// parked)? A difference means something wrote memory during the copy.
function verifySnapshot(file, memory) {
  const snap = readSnapshot(file);
  const copy = new Uint8Array(snap.header.byteLength);
  snap.header.pages.forEach((p, i) => copy.set(snap.data.subarray(i * PAGE, (i + 1) * PAGE), p * PAGE));
  const mem = new Uint8Array(memory.buffer);
  const diff = [];
  for (let p = 0; p < copy.length / PAGE; p++) {
    for (let b = p * PAGE; b < (p + 1) * PAGE; b++) {
      if (copy[b] !== mem[b]) { diff.push(`page ${p} (0x${(p * PAGE).toString(16)}) first byte 0x${b.toString(16)}`); break; }
    }
  }
  console.error(`[jvm-node] verify: ${diff.length} pages differ${diff.length ? ": " + diff.slice(0, 10).join(", ") : ""}`);
}

function fillMemory(memory, snap) {
  const mem = new Uint8Array(memory.buffer);
  snap.header.pages.forEach((p, i) => mem.set(snap.data.subarray(i * PAGE, (i + 1) * PAGE), p * PAGE));
}

async function main() {
  const [mode, site, cwd, ...rest] = process.argv.slice(2);
  // JVM_EXIT_AFTER=<ms>: exit then (with node --cpu-prof, the profiles of every thread are written).
  if (process.env.JVM_EXIT_AFTER) setTimeout(() => { console.error(`[jvm-node] exit after ${process.env.JVM_EXIT_AFTER} ms`); process.exit(3); }, +process.env.JVM_EXIT_AFTER).unref();
  const { jdk, factory, wasmFile, siteId } = loadSite(site);
  let file = null, args = rest, snap = null;
  if (mode === "snapshot" || mode === "restore") [file, ...args] = rest;
  if (mode === "restore") snap = readSnapshot(file, siteId);

  // JVM_STDIN=<file>: standard input, read from that file (then end of file).
  const stdinBytes = process.env.JVM_STDIN ? fs.readFileSync(process.env.JVM_STDIN) : null;
  // JVM_SCRIPT=<file>: live standard input (browser-jvm's stdin shim: a read waits, on its own thread,
  // for bytes pushed in), fed one NRP message at a time: the next line goes in once the renderer has
  // answered the previous one ("NRP {...seq...}"). A line "!snapshot" takes a snapshot there (snapshot
  // mode: written to <file>, then the process exits). Each answer is logged with its time.
  const live = !!process.env.JVM_SCRIPT;
  const script = live ? fs.readFileSync(process.env.JVM_SCRIPT, "utf8").split("\n").filter((l) => l.trim()) : [];
  let stdinAt = 0;
  const stdin = () => (stdinBytes && stdinAt < stdinBytes.length ? stdinBytes[stdinAt++] : null);
  // stdout in lines, decoded as UTF-8. JVM_STAMP=1: each line starts with the ms since this process
  // started. onLine (live mode below) sees each line too.
  let lineBytes = [];
  let onLine = null;
  const out = (b) => {
    if (b === null || b === undefined) return;
    if (b < 0) b += 256;
    if (b !== 10) { lineBytes.push(b); return; }
    const line = Buffer.from(lineBytes).toString("utf8");
    lineBytes = [];
    process.stdout.write((process.env.JVM_STAMP ? `[${ms()}] ` : "") + line + "\n");
    if (onLine) onLine(line);
  };
  const err = (b) => process.stderr.write(String.fromCharCode(b));
  // A trap in a native call: name the last ffi target (snapFfiLast) from java.wasm's name section.
  process.on("uncaughtException", (e) => {
    console.error(e && e.stack || e);
    try {
      const { fn, key } = Module.snapFfiLast();
      const idx = Number(Module.wasmTable.get(fn)?.name);
      let sig = "", k = key >> 3;
      while (k > 1) { sig = "ijfd"[k & 3] + sig; k >>= 2; }
      console.error(`[jvm-node] last ffi call: table ${fn} -> func ${idx} ${funcName(idx)} called as (${sig}) -> ${"vijfd"[key & 7]}`);
    } catch (x) { console.error("[jvm-node] no ffi report: " + x); }
    process.exit(1);
  });
  const funcName = (idx) => {
    const b = fs.readFileSync(path.join(site, "java.wasm"));
    let p = 8;
    const leb = () => { let r = 0, sh = 0, c; do { c = b[p++]; r |= (c & 0x7f) << sh; sh += 7; } while (c & 0x80); return r >>> 0; };
    while (p < b.length) {
      const id = b[p++], size = leb(), end = p + size;
      if (id === 0) {
        const nl = leb(), name = b.toString("latin1", p, p + nl); p += nl;
        if (name === "name") while (p < end) {
          const sub = b[p++], ss = leb(), se = p + ss;
          if (sub === 1) { const n = leb(); for (let i = 0; i < n; i++) { const j = leb(), l = leb(), t = b.toString("utf8", p, p + l); p += l; if (j === idx) return t; } }
          p = se;
        }
      }
      p = end;
    }
    return "?";
  };
  const Module = {
    arguments: args,
    thisProgram: JAVA_HOME + "/bin/java",
    print: (s) => console.log(s),
    printErr: (s) => console.error(s),
    preRun: [() => {
      const FS = Module.FS;
      writeTree(FS, JAVA_HOME, jdk);
      mkdirp(FS, JAVA_HOME + "/bin");
      FS.writeFile(Module.thisProgram, "");
      FS.chmod(Module.thisProgram, 0o755);
      mkdirp(FS, WORK + "/host");
      FS.mount(Module.NODEFS, { root: path.resolve(cwd) }, WORK + "/host");
      FS.chdir(WORK + "/host");
      // /dev/motu-frames (PAGE=1): the renderer's raw frames. Counted here; a page turns them into pictures.
      Module.framesSeen = 0;
      require("./frames-device.js").frameDevice(FS, () => { Module.framesSeen++; });
      process.on("exit", () => { if (Module.framesSeen) console.error(`[jvm-node] ${Module.framesSeen} raw frames on /dev/motu-frames`); });
      // JVM_MOUNTS=/a,/b: host directories mounted at the same path (a classpath of absolute paths).
      for (const dir of (process.env.JVM_MOUNTS || "").split(",").filter(Boolean)) {
        mkdirp(FS, dir);
        FS.mount(Module.NODEFS, { root: dir }, dir);
      }
      // JVM_READS=<file>: record what is read from the mounted host directories (each file's size and
      // the 4 KB pages read), written at exit. motu's wjasm/robo/pack-reads.js turns it into the browser's files.
      if (process.env.JVM_READS) {
        const ops = Module.NODEFS.stream_ops, read = ops.read, PG = 4096;
        Module.reads = new Map();
        ops.read = function (stream, buffer, offset, length, position) {
          const n = read.call(this, stream, buffer, offset, length, position);
          const p = stream.path, pos = position ?? stream.position;
          if (n > 0 && (process.env.JVM_MOUNTS || "").split(",").some((d) => d && p.startsWith(d + "/"))) {
            let r = Module.reads.get(p);
            if (!r) Module.reads.set(p, (r = { size: Module.FS.stat(p).size, pages: new Set() }));
            for (let pg = Math.floor(pos / PG); pg * PG < pos + n; pg++) r.pages.add(pg);
          }
          return n;
        };
        process.on("exit", () => {
          const out = [...Module.reads].map(([path, r]) => ({ path, size: r.size, pages: [...r.pages].sort((a, b) => a - b) }));
          fs.writeFileSync(process.env.JVM_READS, JSON.stringify(out));
          const bytes = out.reduce((s, f) => s + f.pages.length * PG, 0);
          console.error(`[jvm-node] reads: ${out.length} files, ${(bytes / 1048576).toFixed(1)} MB in 4 KB pages -> ${process.env.JVM_READS}`);
        });
      }
      // JVM_CWD: the working directory, when it is not the mounted <cwd>.
      if (process.env.JVM_CWD) FS.chdir(process.env.JVM_CWD);
      mkdirp(FS, "/home/java");
      Object.assign(Module.ENV, { HOME: "/home/java", USER: "java", LANG: "C.UTF-8" });
      FS.init(stdin, out, err);
      // FileInputStream.available asks ioctl FIONREAD on a tty; Emscripten's tty does not answer it, and
      // the JDK then tries lseek ("Invalid seek"). Answer with the bytes left, as browser-jvm's host does.
      const s0 = FS.getStream(0), tty = s0.stream_ops;
      s0.stream_ops = Object.assign({}, tty, {
        ioctl(stream, cmd, argp) {
          if (cmd === 0x541b) {
            const n = live ? Module._jvm_stdin_available() : stdinBytes ? stdinBytes.length - stdinAt : 0;
            new DataView(Module.wasmMemory.buffer).setInt32(argp, n, true);
            return 0;
          }
          return tty.ioctl(stream, cmd, argp);
        },
      });
      if (snap) restoreJsState(Module, snap.header.js);
      if (live && !snap) Module._jvm_stdin_attach();
    }],
    onExit(code) {
      console.error(`[jvm-node] exit ${code} at ${ms()} ms`);
      process.exit(code);
    },
  };

  if (live) {
    let at = 0, sentAt = 0, waiting = null;
    const push = (text) => {
      const bytes = Buffer.from(text, "utf8");
      const inbox = Module._jvm_stdin_inbox(), size = Module._jvm_stdin_inbox_size();
      for (let i = 0; i < bytes.length; i += size) {
        const chunk = bytes.subarray(i, i + size);
        new Uint8Array(Module.wasmMemory.buffer, inbox, chunk.length).set(chunk);
        Module._jvm_stdin_push(chunk.length);
      }
    };
    const takeSnapshot = () => new Promise((resolve, reject) => {
      const t = performance.now();
      Module.snapRequest();
      const poll = () => {
        const { live, parked } = Module.snapCounts();
        if (parked >= live) return resolve(performance.now() - t);
        if (performance.now() - t > 60000) return reject(new Error(`snapshot: ${parked} of ${live} threads parked after 60 s`));
        setTimeout(poll, 5);
      };
      poll();
    });
    // SNAP_GC=1: before parking, ask the JVM to collect and zero its free heap (MotuSnapGc, started with
    // -Dmotu.snapgc=true), through a file in its /tmp; both files are gone again before the snapshot.
    const collectBeforeSnapshot = () => new Promise((resolve, reject) => {
      const FS = Module.FS, ask = "/tmp/motu-snapgc", done = ask + ".done", t = performance.now();
      FS.writeFile(ask, "");
      const poll = () => {
        // Complete once its line ends (the file exists, empty, a moment before it is written).
        const text = FS.analyzePath(done).exists ? new TextDecoder().decode(FS.readFile(done)) : "";
        if (text.endsWith("\n")) {
          const answer = text.trim();
          FS.unlink(ask); FS.unlink(done);
          if (answer.startsWith("error")) return reject(new Error(`snapshot GC: ${answer}`));
          const [zeroed, javaMs, ...pools] = answer.split(" ");
          console.error(`[jvm-node] collected before the snapshot: ${(zeroed / 1048576).toFixed(0)} MB of free heap zeroed, ${javaMs} ms in Java, ${(performance.now() - t).toFixed(0)} ms in all; pools used/committed:${pools.map((x) => " " + x).join("")}`);
          return resolve();
        }
        if (performance.now() - t > 120000) return reject(new Error("snapshot GC: no answer after 120 s (is -Dmotu.snapgc=true set?)"));
        setTimeout(poll, 20);
      };
      poll();
    });
    const next = async () => {
      while (at < script.length) {
        const line = script[at++];
        if (line.startsWith("!snapshot")) {
          if (process.env.SNAP_GC === "1") await collectBeforeSnapshot();
          const parkMs = await takeSnapshot();
          const r = writeSnapshot(file, Module.wasmMemory, captureJsState(Module), siteId);
          console.error(`[jvm-node] snapshot at ${ms()} ms: ${Module.snapCounts().parked} threads parked in ${parkMs.toFixed(0)} ms; memory ${(r.bytes / 1048576).toFixed(0)} MB, stored ${(r.stored / 1048576).toFixed(1)} MB, written in ${r.ms.toFixed(0)} ms`);
          // SNAP_CONTINUE=<script>: resume the same workers in place and go on with that script.
          if (!process.env.SNAP_CONTINUE) process.exit(0);
          script.push(...fs.readFileSync(process.env.SNAP_CONTINUE, "utf8").split("\n").filter((l) => l.trim()));
          Module.snapContinue();
          console.error(`[jvm-node] continued in place at ${ms()} ms`);
          continue;
        }
        const msg = JSON.parse(line);
        waiting = msg.seq;
        sentAt = performance.now();
        push(line + "\n");
        return;
      }
    };
    onLine = (l) => {
      if (!l.startsWith("NRP ")) return;
      let m;
      try { m = JSON.parse(l.slice(4)); } catch { return; }
      if (m.seq !== waiting || m.type === "event") return; // events come before the answer, under its seq
      console.error(`[jvm-node] seq ${m.seq} ${m.type} at ${ms()} ms, answered in ${(performance.now() - sentAt).toFixed(0)} ms`);
      waiting = null;
      next();
    };
    // Fed once the program runs (run, snapshot) or its threads are back (restore).
    Module.snapLiveStart = () => next();
    if (mode !== "restore") Module.onRuntimeInitialized = () => next();
  }

  if (mode === "snapshot") {
    Module.onSnapshot = () => {
      const r = writeSnapshot(file, Module.wasmMemory, captureJsState(Module), siteId);
      console.error(`[jvm-node] snapshot at ${ms()} ms: memory ${(r.bytes / 1048576).toFixed(0)} MB, stored ${(r.stored / 1048576).toFixed(1)} MB, written in ${r.ms.toFixed(0)} ms (scan ${r.scanMs.toFixed(0)} ms)`);
      if (process.env.SNAP_VERIFY) verifySnapshot(file, Module.wasmMemory);
      if (process.env.SNAP_CONTINUE) setTimeout(() => Module.snapContinue(), Number(process.env.SNAP_CONTINUE_DELAY_MS || 0));
      else process.exit(0);
    };
  }
  if (mode === "restore") {
    const pages = snap.header.byteLength / 65536;
    const wasmModule = new WebAssembly.Module(fs.readFileSync(wasmFile));
    Module.noInitialRun = true;
    Module.instantiateWasm = (imports, done) => {
      const memory = Object.values(imports).flatMap((m) => Object.values(m)).find((v) => v instanceof WebAssembly.Memory);
      const grow = pages - memory.buffer.byteLength / 65536;
      if (grow > 0) memory.grow(grow);
      fillMemory(memory, snap);
      WebAssembly.instantiate(wasmModule, imports).then((instance) => {
        done({ exports: Object.assign({}, instance.exports, { __wasm_call_ctors: () => Module.snapRestoreRuntime() }) }, wasmModule);
      });
      return {};
    };
    Module.onRuntimeInitialized = () => {
      if (process.env.SNAP_VERIFY) {
        // Debug: what did runtime start-up write over the snapshot?
        const mem = new Uint8Array(Module.wasmMemory.buffer);
        const have = new Map(snap.header.pages.map((p, i) => [p, i]));
        const diff = [];
        for (let p = 0; p < mem.length / PAGE; p++) {
          const i = have.get(p);
          for (let b = 0; b < PAGE; b++) {
            const want = i === undefined ? 0 : snap.data[i * PAGE + b];
            if (mem[p * PAGE + b] !== want) {
              let last = b; for (let c = b; c < PAGE; c++) if (mem[p * PAGE + c] !== (i === undefined ? 0 : snap.data[i * PAGE + c])) last = c;
              diff.push(`0x${(p * PAGE + b).toString(16)}..0x${(p * PAGE + last).toString(16)}`);
              break;
            }
          }
        }
        console.error(`[jvm-node] verify restore: ${diff.length} pages changed by start-up: ${diff.slice(0, 20).join(", ")}`);
      }
      if (process.env.SNAP_WATCH) {
        // Debug: report when watched words leave their snapshot value.
        const u32 = new Uint32Array(Module.wasmMemory.buffer);
        const addrs = process.env.SNAP_WATCH.split(",").map((a) => parseInt(a, 16));
        const last = addrs.map((a) => u32[a >>> 2]);
        const t0 = performance.now();
        const poll = () => {
          addrs.forEach((a, i) => {
            const v = u32[a >>> 2];
            if (v !== last[i]) {
              console.error(`[watch] +${(performance.now() - t0).toFixed(1)} ms 0x${a.toString(16)}: ${last[i].toString(16)} -> ${v.toString(16)}`);
              last[i] = v;
            }
          });
          setImmediate(poll);
        };
        setImmediate(poll);
      }
      const n = Module.snapResumeThreads();
      console.error(`[jvm-node] restore: ${n} threads resumed at ${ms()} ms`);
      if (Module.snapLiveStart) Module.snapLiveStart();
    };
  }
  await factory(Module);
}

main().catch((e) => { console.error(e); process.exit(1); });
