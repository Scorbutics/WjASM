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
const { pipeState, restorePipes } = require("./web/pipes.js");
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
      let mode;
      try { mode = FS.stat(full).mode; } catch (e) { console.error(`[jvm-node] cannot stat ${full}: ${e.name} ${e.errno}`); throw e; }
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

function statOpen(FS, s) {
  try { return FS.stat(s.path); }
  catch (e) { throw new Error(`snapshot: descriptor ${s.fd} is open on ${s.path}, which has no file behind it (errno ${e && e.errno}): it cannot be opened again`); }
}

// The JS-side state a snapshot needs, read on the runtime thread.
function captureJsState(Module) {
  const FS = Module.FS;
  const streams = [];
  const pipes = pipeState();
  for (const s of FS.streams) {
    if (!s || s.fd <= 2) continue;
    if (pipes.takes(s)) continue;
    let st = hostFile(s.path) ? statOpen(FS, s) : null;
    if (st && !FS.isFile(st.mode)) st = null; // devices (/dev/urandom): nothing to compare
    streams.push({ fd: s.fd, path: s.path, flags: s.flags, position: s.position, size: st ? st.size : undefined, mtime: st ? +st.mtime : undefined });
  }
  const enc = (files) => files.map(([p, d]) => [p, Buffer.from(d).toString("base64")]);
  return {
    streams,
    pipes: pipes.taken((d) => Buffer.from(d).toString("base64")),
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
  restorePipes(Module, js.pipes, (d) => new Uint8Array(Buffer.from(d, "base64")));
  FS.chdir(js.cwd);
}

// Sparse: linear memory is mostly zero pages (HotSpot's reservations are
// real allocations here), so only non-zero 64 KB pages are stored.
//   "SNAP" u32 headerLength, header JSON (padded to 8 bytes), then the pages listed in it.
const PAGE = 65536;
const ZERO_PAGE = Buffer.alloc(PAGE);

function writeSnapshot(file, memory, js, siteId, threads, jitGroups = []) {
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
  // threads: how many it resumes, so that a page has that many workers ready (snap-web.js, pthreadPoolSize).
  const json = Buffer.from(JSON.stringify({ byteLength: mem.length, pages, siteId, threads, jitGroups, js }));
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
  // JVM_PLUGIN=<file>: a CommonJS module that drives the program (a renderer's protocol, a scripted session).
  // It exports (api) => hooks, called before the runtime starts:
  //   api   { Module, mode, file, ms, push(text), snapshot(), resume(), exit(code) }
  //         push: bytes into live standard input (browser-jvm's stdin shim: a read waits, on its own thread,
  //         for bytes pushed in); snapshot(): park every thread and write <file> (resolves when written);
  //         resume(): the parked threads go on in place.
  //   hooks { stdin: true for live standard input, preRun(FS) (devices, files), line(text) (each line of
  //         standard output), start() (once the program runs, or its threads are back after a restore) }
  const api = {};
  const hooks = process.env.JVM_PLUGIN ? require(path.resolve(process.env.JVM_PLUGIN))(api) || {} : {};
  const live = !!hooks.stdin;
  let stdinAt = 0;
  const stdin = () => (stdinBytes && stdinAt < stdinBytes.length ? stdinBytes[stdinAt++] : null);
  // stdout in lines, decoded as UTF-8. JVM_STAMP=1: each line starts with the ms since this process
  // started. A plugin sees each line too.
  let lineBytes = [];
  const onLine = hooks.line || null;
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
  // The JIT's merged modules its threads instantiated, [address, length] (jit_install.js, SNAP_JIT_GROUPS):
  // in the snapshot's header, for a page to compile them before its threads need them (snap.js).
  const jitGroups = new Map();
  if (mode === "snapshot") process.env.SNAP_JIT_GROUPS = "1";
  const Module = {
    snapJitGroup: (ptr, len) => { jitGroups.set(ptr, len); },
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
      if (hooks.preRun) hooks.preRun(FS);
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
            new DataView(Module.wasmMemory.buffer).setInt32(argp >>> 0, n, true); // pointers: unsigned (above 2 GB)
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

  const push = (text) => {
    const bytes = Buffer.from(text, "utf8");
    const inbox = Module._jvm_stdin_inbox() >>> 0, size = Module._jvm_stdin_inbox_size();
    for (let i = 0; i < bytes.length; i += size) {
      const chunk = bytes.subarray(i, i + size);
      new Uint8Array(Module.wasmMemory.buffer, inbox, chunk.length).set(chunk);
      Module._jvm_stdin_push(chunk.length);
    }
  };
  const park = () => new Promise((resolve, reject) => {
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
  const snapshot = async () => {
    if (!file) throw new Error("snapshot: no snapshot file (mode snapshot <site> <cwd> <file>)");
    const parkMs = await park();
    const r = writeSnapshot(file, Module.wasmMemory, captureJsState(Module), siteId, Module.snapCounts().parked, [...jitGroups]);
    console.error(`[jvm-node] snapshot at ${ms()} ms: ${Module.snapCounts().parked} threads parked in ${parkMs.toFixed(0)} ms; memory ${(r.bytes / 1048576).toFixed(0)} MB, stored ${(r.stored / 1048576).toFixed(1)} MB, written in ${r.ms.toFixed(0)} ms`);
  };
  const resume = () => { Module.snapContinue(); console.error(`[jvm-node] continued in place at ${ms()} ms`); };
  Object.assign(api, { Module, mode, file, ms, push, snapshot, resume, exit: (code) => process.exit(code) });
  if (hooks.start) {
    // Once the program runs (run, snapshot) or its threads are back (restore).
    Module.snapLiveStart = () => hooks.start();
    if (mode !== "restore") Module.onRuntimeInitialized = () => hooks.start();
  }

  if (mode === "snapshot") {
    Module.onSnapshot = () => {
      const r = writeSnapshot(file, Module.wasmMemory, captureJsState(Module), siteId, Module.snapCounts().parked, [...jitGroups]);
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
      Module.snapImports = imports; // restorePipes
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
