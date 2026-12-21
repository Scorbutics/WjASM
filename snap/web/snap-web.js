// The browser side of the spike: runs the wasm JDK on this page, snapshots it
// into IndexedDB when Java calls Snap.take(), or restores such a snapshot.
// The same steps as snap/jvm-node.js, with the browser's storage and fetch.
"use strict";
(async function () {
  const q = new URLSearchParams(location.search);
  const mode = q.get("mode") || "run";
  const site = q.get("site") || "../../out/snap";
  const key = q.get("key") || "default";
  const main = q.get("main") || "SnapProbe";
  const args = (q.get("args") || "").split(" ").filter(Boolean);
  const flags = (q.get("flags") || "-XX:+UseSerialGC -XX:+ReduceSignalUsage -XX:-UsePerfData -XX:ReservedCodeCacheSize=16m -XX:CompressedClassSpaceSize=64m -XX:MaxMetaspaceSize=128m -Xmx128m -Xms16m --enable-native-access=ALL-UNNAMED").split(" ").filter(Boolean);
  const classes = (q.get("classes") || "Snap SnapProbe SnapProbe$Loaded Steps Taker ThreadList").split(" ").filter(Boolean);
  // mode=restore with &snap=<url>: a snapshot file written by snap/jvm-node.js (gzip if it ends in .gz)
  // instead of IndexedDB; &files=<url>: host files it needs (motu wjasm/robo/pack-reads.js); &script=<url>: NRP
  // messages fed to standard input after the restore, one per answer (as JVM_SCRIPT in jvm-node.js).
  // &snapsplit=<part>,<total>: that snapshot in parts (fetchSnapshot).
  const snapUrl = q.get("snap"), filesUrl = q.get("files"), scriptUrl = q.get("script");
  // ?bridge (with mode=restore): the renderer of the page that frames this one, as motu's lagoon speaks to
  // its in-browser renderer (@motujs/native-islands FrameSocket): NRP messages posted in as
  // { motuNrp: text }, every answer posted back the same way, and motuNrpReady / motuNrpCredit /
  // motuNrpProgress / motuNrpFailed around them.
  const BRIDGE = q.has("bridge") && window.parent !== window;
  const toParent = (m, transfer) => { if (BRIDGE) window.parent.postMessage(m, "*", transfer || []); };

  const PAGE = 65536, WORK = "/work", APP = WORK + "/app", JAVA_HOME = "/jdk";
  const spike = (window.__spike = { mode, done: false, code: null, lines: [], marks: {}, info: {} });
  const mark = (name) => { spike.marks[name] = Math.round(performance.now()); };
  const status = (s) => { document.getElementById("status").textContent = s; };
  const outEl = document.getElementById("out");
  let onNrp = null;
  const line = (s) => {
    const nrp = s.startsWith("NRP ");
    // A bridge's answers carry its frames (PNG in base64): not kept, not shown.
    if (!(BRIDGE && nrp)) { spike.lines.push(s); outEl.textContent += s + "\n"; }
    if (!spike.marks.firstLine) mark("firstLine");
    if (onNrp && s.startsWith("NRP ")) { try { onNrp(JSON.parse(s.slice(4))); } catch (e) { console.error(e); } }
  };
  const finish = (code, error) => {
    spike.code = code; spike.error = error || null; spike.done = true; mark("done");
    toParent({ motuNrpFailed: error ? String(error).slice(0, 300) : `the JVM exited with ${code}` });
    status(`${mode}: ${error ? "error: " + error : "exit " + code} — ` + Object.entries(spike.marks).map(([k, v]) => `${k} ${v} ms`).join(", "));
  };
  window.addEventListener("error", (e) => { if (!spike.done) finish(-1, String(e.message)); });
  window.addEventListener("unhandledrejection", (e) => { if (!spike.done) finish(-1, e.reason && e.reason.errno !== undefined ? `ErrnoError ${e.reason.errno}` : String(e.reason && e.reason.stack || e.reason)); });

  if (!crossOriginIsolated) { finish(-1, "page is not cross-origin isolated"); return; }

  // IndexedDB: one store, snapshot records by key.
  const db = await new Promise((res, rej) => {
    const r = indexedDB.open("wasm-jvm-snap", 1);
    r.onupgradeneeded = () => r.result.createObjectStore("snaps");
    r.onsuccess = () => res(r.result);
    r.onerror = () => rej(r.error);
  });
  const idb = (op, ...a) => new Promise((res, rej) => {
    const tx = db.transaction("snaps", op === "get" ? "readonly" : "readwrite");
    const r = tx.objectStore("snaps")[op](...a);
    tx.oncomplete = () => res(r.result);
    tx.onerror = () => rej(tx.error);
  });

  // Raw frames by the renderer's sequence number (frames-device.js), and the PNG the lagoon is sent: the
  // browser's own encoder, as CheerpJ's page does, not one in the JVM.
  const rawFrames = new Map();

  // Live frames drawn on the GPU (motu aosp-wasm/gl/SkiaWebGLOffscreen.cpp): hwui's render thread, a worker, posts
  // each as an ImageBitmap. A restored page that answers a page in this browser asks for them (not
  // `?cpu`, and WebGL2 on an OffscreenCanvas here). One per answer naming a GL frame ("gl"), in order:
  // an answer can come before its frame (hwui lets the JVM go on once the frame is synced, and draws
  // it after), and then waits for it.
  // Asked where the render thread will ask it, in a worker (a browser may have WebGL2 on its page and not
  // in a worker); answered long before the renderer asks (it asks after the restore, at its first frame).
  const GL_ASKED = BRIDGE && mode === "restore" && !q.has("cpu") && typeof OffscreenCanvas !== "undefined";
  let GL_WANTED = false;
  if (GL_ASKED) {
    const probe = new Worker(URL.createObjectURL(new Blob([
      'let ok = false; try { const gl = new OffscreenCanvas(1, 1).getContext("webgl2"); ok = !!gl; gl?.getExtension("WEBGL_lose_context")?.loseContext(); } catch {} postMessage(ok);',
    ], { type: "text/javascript" })));
    probe.onmessage = (e) => { GL_WANTED = e.data === true; probe.terminate(); };
  }
  let glLatest = null, glMade = 0, glTaken = 0, glOrder = Promise.resolve();
  // Answers waiting for their picture, oldest first: a page that has the next tick on its way while this
  // one's picture is drawn (see `pictures`) has more than one.
  const glWaiters = [];
  if (GL_ASKED) {
    const Native = window.Worker;
    const Hooked = function (...args) {
      const w = new Native(...args);
      w.addEventListener("message", (e) => {
        const d = e.data;
        if (!d || !(d.motuGLFrame || d.motuGLPixels)) return;
        // Pixels: the pipeline's fallback without the GPU. Made bitmaps in order, as frames come.
        glOrder = glOrder.then(async () => {
          const bitmap = d.motuGLFrame || await createImageBitmap(new ImageData(new Uint8ClampedArray(d.motuGLPixels), d.width, d.height));
          glLatest?.bitmap.close();
          glLatest = { bitmap, width: d.width, height: d.height };
          glMade++;
          serveGl();
        });
      });
      return w;
    };
    Hooked.prototype = Native.prototype;
    window.Worker = Hooked;
  }
  const takeGl = () => { const f = glLatest; glLatest = null; glTaken = Math.max(glTaken, glMade); return f; };
  function serveGl() {
    while (glWaiters.length && glMade >= glWaiters[0].need) { const w = glWaiters.shift(); clearTimeout(w.timer); w.ok(takeGl()); }
  }
  // The picture of the next answer that has one: the render thread's next frame, in order.
  function nextGlFrame(ms) {
    const need = ++glTaken;
    if (glMade >= need) return Promise.resolve(takeGl());
    return new Promise((ok) => {
      const w = { need, ok, timer: 0 };
      w.timer = setTimeout(() => { const i = glWaiters.indexOf(w); if (i >= 0) glWaiters.splice(i, 1); ok(takeGl()); }, ms);
      glWaiters.push(w);
    });
  }
  let canvas = null;
  async function pngOf(f) {
    const t = performance.now();
    if (!canvas || canvas.width !== f.width || canvas.height !== f.height) canvas = new OffscreenCanvas(f.width, f.height);
    canvas.getContext("2d").putImageData(new ImageData(WjasmFrames.toRgba(f.pixels), f.width, f.height), 0, 0);
    const blob = await canvas.convertToBlob({ type: "image/png" });
    const url = await new Promise((res, rej) => { const r = new FileReader(); r.onload = () => res(r.result); r.onerror = () => rej(r.error); r.readAsDataURL(blob); });
    const out = { frame: "png", png: url.slice(url.indexOf(",") + 1), width: f.width, height: f.height };
    if (crypto.subtle) out.pngSha256 = [...new Uint8Array(await crypto.subtle.digest("SHA-256", await blob.arrayBuffer()))].map((b) => b.toString(16).padStart(2, "0")).join("");
    spike.info.pngMs = (spike.info.pngMs || 0) + (performance.now() - t); spike.info.pngs = (spike.info.pngs || 0) + 1;
    return out;
  }

  // The picture as decoded pixels, moved to the page that asked for them (motu's FrameSocket says so once
  // it is ready): no PNG to encode here and decode there.
  // Made in a worker: this thread answers the JVM's file system calls (PROXY_TO_PTHREAD), and the
  // swizzle and the bitmap are some 12 ms a frame it would not answer them.
  let bitmaps = false, bitmapWorker = null, bitmapNext = 0;
  // The page takes a tick's picture apart from its answer (motu's FrameSocket says so with `bitmaps`):
  // the answer goes as soon as the JVM gives it, and the page sends the next request while the render
  // thread still draws this one's picture — the JVM's thread and the render thread work at the same time.
  let pictures = false;
  const bitmapWaiting = new Map();
  const BITMAP_WORKER = `onmessage = async (e) => {
    const { id, width, height, buffer, offset } = e.data;
    const words = new Uint32Array(buffer, offset, width * height);
    for (let i = 0; i < words.length; i++) { const v = words[i]; words[i] = (v & 0xff00ff00) | ((v >>> 16) & 0xff) | ((v & 0xff) << 16); }
    const bitmap = await createImageBitmap(new ImageData(new Uint8ClampedArray(buffer, offset, width * height * 4), width, height));
    postMessage({ id, bitmap }, [bitmap]);
  };`;
  function bitmapOf(f) {
    const t = performance.now();
    if (!bitmapWorker) {
      bitmapWorker = new Worker(URL.createObjectURL(new Blob([BITMAP_WORKER], { type: "text/javascript" })));
      bitmapWorker.onmessage = (e) => { const w = bitmapWaiting.get(e.data.id); bitmapWaiting.delete(e.data.id); w && w(e.data.bitmap); };
    }
    // The record's own copy goes to the worker whole when the pixels are all of it; else a copy of them.
    const px = f.pixels.byteLength + 24 === f.pixels.buffer.byteLength && f.pixels.byteOffset === 24 ? f.pixels : f.pixels.slice();
    const id = ++bitmapNext;
    return new Promise((ok) => {
      bitmapWaiting.set(id, (bitmap) => {
        spike.info.bitmapMs = (spike.info.bitmapMs || 0) + (performance.now() - t); spike.info.bitmaps = (spike.info.bitmaps || 0) + 1;
        ok(bitmap);
      });
      bitmapWorker.postMessage({ id, width: f.width, height: f.height, buffer: px.buffer, offset: px.byteOffset }, [px.buffer]);
    });
  }

  async function fetchBytes(url) {
    const r = await fetch(url);
    if (!r.ok) throw new Error(url + ": " + r.status);
    spike.info.downloaded = (spike.info.downloaded || 0) + Number(r.headers.get("content-length") || 0);
    const body = url.endsWith(".gz") ? r.body.pipeThrough(new DecompressionStream("gzip")) : r.body;
    return new Uint8Array(await new Response(body).arrayBuffer());
  }
  // &snapsplit=<part>,<total>: the snapshot as <snap>.0, <snap>.1, … of <part> bytes each (the last one
  // shorter), fetched together, each written in place: a browser caches pieces of that size where it
  // would not keep one file of hundreds of MB, and the whole is never held twice.
  async function fetchSnapshot(url) {
    const split = q.get("snapsplit");
    if (!split) return fetchBytes(url);
    const [part, total] = split.split(",").map(Number);
    if (!(part > 0 && total > 0)) throw new Error("snapsplit: <part bytes>,<total bytes>, not " + split);
    const whole = new Uint8Array(total);
    await Promise.all(Array.from({ length: Math.ceil(total / part) }, async (_, i) => {
      const b = await fetchBytes(url + "." + i), want = Math.min(part, total - i * part);
      if (b.length !== want) throw new Error(url + "." + i + ": " + b.length + " bytes, not " + want);
      whole.set(b, i * part);
    }));
    return whole;
  }
  function parseHead(bytes, magic) {
    const m = String.fromCharCode(...bytes.subarray(0, 4));
    if (m !== magic) throw new Error("not a " + magic + " file");
    const len = new DataView(bytes.buffer, bytes.byteOffset).getUint32(4, true);
    return { header: JSON.parse(new TextDecoder().decode(bytes.subarray(8, 8 + len))), data: bytes.subarray(8 + len) };
  }
  // The Node snapshot format: JS-side files are base64.
  function fromNodeSnapshot(bytes) {
    const { header, data } = parseHead(bytes, "SNAP");
    const dec = (files) => files.map(([p, b64]) => [p, Uint8Array.from(atob(b64), (c) => c.charCodeAt(0))]);
    return { byteLength: header.byteLength, pages: header.pages, data, js: Object.assign({}, header.js, { work: dec(header.js.work), tmp: dec(header.js.tmp) }) };
  }
  // Each packed file at its full size, backed by the pages a recorded restore read (as Emscripten's
  // createLazyFile builds a node). A page the pack lacks is fetched then, synchronously, from the
  // server's /host/ route (file reads are proxied to this, the page's main thread, where a synchronous
  // request is still allowed), 64 KB at a time. Failing it instead (EIO) is not safe: a class loader
  // that meets an I/O error may treat the class as absent and go on, and the renderer then misbehaves
  // with no exception at all (Phase 5: Chrome's `frames` benchmark, restored with the `after` pack).
  const HOST = q.get("host") || "/host"; // &host=<url prefix>: where /host/<path> pages are served
  const CHUNK = 16; // pages of 4 KB per request
  spike.info.missedPages = 0; spike.info.missFetches = 0; spike.info.missMs = 0;
  function fetchPages(path, size, first) {
    const t = performance.now();
    const start = first * 4096, end = Math.min(size, start + CHUNK * 4096) - 1;
    const xhr = new XMLHttpRequest();
    xhr.open("GET", HOST + path, false);
    xhr.setRequestHeader("Range", `bytes=${start}-${end}`);
    xhr.overrideMimeType("text/plain; charset=x-user-defined");
    xhr.send(null);
    if (xhr.status !== 206 && xhr.status !== 200) throw new Error(`HTTP ${xhr.status}`);
    const text = xhr.responseText, skip = xhr.status === 200 ? start : 0;
    const bytes = new Uint8Array(end - start + 1);
    for (let i = 0; i < bytes.length; i++) bytes[i] = text.charCodeAt(skip + i) & 0xff;
    spike.info.missFetches++; spike.info.missMs += performance.now() - t;
    return bytes;
  }
  // A host file at its full size, backed by `pages` (page number -> 4 KB) and filled on demand.
  function sparseFile(FS, f, pages) {
    const dir = f.path.slice(0, f.path.lastIndexOf("/"));
    mkdirp(FS, dir);
    const node = FS.createFile(dir, f.path.slice(dir.length + 1), { isDevice: false }, true, false);
    node.contents = { length: f.size, sparse: true };
    Object.defineProperties(node, { usedBytes: { get: () => f.size } });
    const ops = Object.assign({}, node.stream_ops);
    ops.read = (stream, buffer, offset, length, position) => {
      const end = Math.min(f.size, position + length);
      for (let p = position; p < end;) {
        const pg = Math.floor(p / 4096);
        let page = pages.get(pg);
        if (!page) {
          let bytes;
          try { bytes = fetchPages(f.path, f.size, pg); } catch (e) {
            console.error(`page ${pg} of ${f.path}: ${e.message}`);
            throw new FS.ErrnoError(29 /* EIO */);
          }
          for (let i = 0; i * 4096 < bytes.length; i++) {
            if (!pages.has(pg + i)) { pages.set(pg + i, bytes.subarray(i * 4096, (i + 1) * 4096)); spike.info.missedPages++; }
          }
          page = pages.get(pg);
        }
        const from = p - pg * 4096, n = Math.min(4096 - from, end - p);
        buffer.set(page.subarray(from, from + n), offset + (p - position));
        p += n;
      }
      return Math.max(0, end - position);
    };
    node.stream_ops = ops;
    return node;
  }
  function writePackedFiles(FS, pack) {
    let at = 0;
    for (const f of pack.header) {
      const pages = new Map();
      for (const pg of f.pages) { pages.set(pg, pack.data.subarray(at, at + 4096)); at += 4096; }
      if (FS.analyzePath(f.path).exists) { console.warn("packed file already there: " + f.path); continue; }
      creating++;
      try { sparseFile(FS, f, pages); } finally { creating--; }
    }
  }
  // Files the pack does not have at all (a class directory's .class never opened before the snapshot):
  // a lookup that finds nothing below a mounted directory asks the server (/host-stat/) and creates the
  // file (no pages yet) or the directory. Answers are remembered, absent ones too (class loaders probe
  // many paths that do not exist).
  // A static host has no server to ask: `&hoststat=<url>` names host.json (motu wjasm/stage-web.js), the mounts
  // and the answers to every stat the page may ask, prepared when the renderer was staged.
  let creating = 0, hostMounts = [], hostTable = null;
  const statCache = new Map();
  function hostStat(path) {
    if (hostTable) return hostTable[path] ?? null;
    if (statCache.has(path)) return statCache.get(path);
    const xhr = new XMLHttpRequest();
    xhr.open("GET", "/host-stat" + path, false);
    xhr.send(null);
    const r = xhr.status === 200 ? JSON.parse(xhr.responseText) : null;
    statCache.set(path, r);
    (spike.info.statPaths = spike.info.statPaths || []).push(path + (r ? "" : " (none)"));
    spike.info.hostStats = (spike.info.hostStats || 0) + 1;
    return r;
  }
  // A directory below a mounted one is filled in from the host's listing the first time it is listed
  // or a lookup in it fails: a class loader may list a directory instead of looking a name up, and
  // a directory made for packed files holds only those.
  const expanded = new Set();
  const dbgRe = q.get("debugPaths") ? new RegExp(q.get("debugPaths")) : null;
  const underMount = (p) => hostMounts.some((m) => p === m || p.startsWith(m + "/"));
  function expand(FS, path) {
    if (expanded.has(path) || !underMount(path)) return;
    expanded.add(path);
    const st = hostStat(path);
    if (!st || !st.dir) return;
    creating++;
    try {
      for (const e of st.entries) {
        const child = path + "/" + e.name;
        if (FS.analyzePath(child).exists) continue;
        if (e.dir) FS.mkdir(child); else sparseFile(FS, { path: child, size: e.size }, new Map());
        spike.info.hostFiles = (spike.info.hostFiles || 0) + 1;
      }
    } finally { creating--; }
  }
  function hookHostLookups(FS) {
    if (q.get("debugPaths")) {
      // Debugging aid: every stat/open/lstat whose path matches &debugPaths=<regexp>, with its outcome.
      const re = new RegExp(q.get("debugPaths"));
      for (const fn of ["stat", "lstat", "open", "readdir", "lookupPath"]) {
        const orig = FS[fn];
        FS[fn] = function (p, ...rest) {
          const show = typeof p === "string" && re.test(p);
          try { const r = orig.call(this, p, ...rest); if (show) (spike.info.paths = spike.info.paths || []).push(fn + " " + p + " ok"); return r; }
          catch (e) { if (show) (spike.info.paths = spike.info.paths || []).push(fn + " " + p + " errno " + e.errno); throw e; }
        };
      }
    }
    const dirOps = FS.lookupPath("/").node.node_ops;
    const lookup = dirOps.lookup, readdir = dirOps.readdir;
    dirOps.readdir = function (node) {
      if (!creating) expand(FS, FS.getPath(node));
      return readdir.call(this, node);
    };
    dirOps.lookup = function (parent, name) {
      try { return lookup.call(this, parent, name); } catch (e) {
        if (creating || !(e instanceof FS.ErrnoError) || e.errno !== 44 /* ENOENT */) throw e;
        const dir = FS.getPath(parent), path = (dir + "/" + name).replace(/^\/\//, "/");
        if (q.get("debugLookups")) (spike.info.enoent = spike.info.enoent || []).push(path);
        if (dbgRe && dbgRe.test(path)) (spike.info.paths = spike.info.paths || []).push(`hook ${path}: under ${underMount(dir)} expanded ${expanded.has(dir)}`);
        if (underMount(dir)) {
          if (expanded.has(dir)) throw e; // listed already: it is not there
          expand(FS, dir);
        } else if (hostMounts.some((m) => m === path || m.startsWith(path + "/"))) {
          // A directory on the way down to a mounted one (/mnt, /home/...).
          creating++;
          try { FS.mkdir(path); } finally { creating--; }
        } else throw e;
        // Through the name table: MEMFS's own lookup always throws, it finds nodes only there.
        return FS.lookupNode(parent, name);
      }
    };
  }



  function loadScript(src) {
    return new Promise((res, rej) => {
      const s = document.createElement("script");
      s.src = src; s.onload = res; s.onerror = () => rej(new Error("cannot load " + src));
      document.head.appendChild(s);
    });
  }
  const mkdirp = (FS, p) => { let at = ""; for (const part of p.split("/").filter(Boolean)) { at += "/" + part; if (!FS.analyzePath(at).exists) FS.mkdir(at); } };
  const writeTree = (FS, dir, files) => { for (const [rel, data] of files) { const p = dir + "/" + rel; mkdirp(FS, p.slice(0, p.lastIndexOf("/"))); FS.writeFile(p, data, { canOwn: true }); } };
  const readTree = (FS, dir) => {
    const files = [];
    (function walk(p, rel) {
      if (!FS.analyzePath(p).exists) return;
      for (const name of FS.readdir(p)) {
        if (name === "." || name === "..") continue;
        const full = p + "/" + name, sub = rel ? rel + "/" + name : name;
        const m = FS.stat(full).mode;
        if (FS.isDir(m)) walk(full, sub); else if (FS.isFile(m)) files.push([sub, FS.readFile(full)]);
      }
    })(dir, "");
    return files;
  };

  // What Emscripten keeps in JS that the snapshot needs (see jvm-node.js).
  function captureJsState(FS) {
    const streams = [];
    for (const s of FS.streams) if (s && s.fd > 2) streams.push({ fd: s.fd, path: s.path, flags: s.flags, position: s.position });
    return { streams, work: readTree(FS, WORK), tmp: readTree(FS, "/tmp"), cwd: FS.cwd() };
  }
  function restoreJsState(FS, js) {
    writeTree(FS, WORK, js.work);
    writeTree(FS, "/tmp", js.tmp);
    for (const { fd, path, flags, position } of js.streams) {
      let s;
      try { s = FS.open(path, flags & ~(0o100 | 0o1000)); }
      catch (e) { throw new Error(`the snapshot had ${path} open, and this page cannot open it (errno ${e && e.errno}): is its folder served?`); }
      if (s.fd !== fd) { FS.closeStream(s.fd); s.fd = fd; FS.streams[fd] = s; }
      s.position = position;
    }
    try { FS.chdir(js.cwd); }
    catch (e) { throw new Error(`the snapshot ran in ${js.cwd}, which this page does not have (errno ${e && e.errno}): is its folder served?`); }
  }

  // Sparse memory: the non-zero 64 KB pages, packed.
  function capturePages(memory) {
    const words = new Int32Array(memory.buffer), bytes = new Uint8Array(memory.buffer);
    const pages = [];
    for (let p = 0, n = words.length / (PAGE / 4); p < n; p++) {
      for (let w = p * (PAGE / 4), end = w + PAGE / 4; w < end; w++) if (words[w] !== 0) { pages.push(p); break; }
    }
    const data = new Uint8Array(pages.length * PAGE);
    pages.forEach((p, i) => data.set(bytes.subarray(p * PAGE, (p + 1) * PAGE), i * PAGE));
    return { byteLength: bytes.length, pages, data };
  }

  try {
    mark("start");
    toParent({ motuNrpCredit: { text: "WjASM: OpenJDK in WebAssembly", href: "https://github.com/Scorbutics/WjASM" } });
    toParent({ motuNrpProgress: { step: "runtime", at: Math.round(performance.now()) } });
    let snap = null;
    const loads = [
      JvmHost.fetchBundle(site + "/jdk.bundle.gz"),
      WebAssembly.compileStreaming(fetch(site + "/java.wasm")),
      loadScript(site + "/java.js"),
    ];
    if (mode === "restore") loads.push(snapUrl ? fetchSnapshot(snapUrl).then(fromNodeSnapshot) : idb("get", key));
    loads.push(filesUrl ? fetchBytes(filesUrl).then((b) => parseHead(b, "FILS")) : null);
    const hostUrl = q.get("hoststat");
    const mountsLoad = !filesUrl ? null : hostUrl
      ? fetch(hostUrl).then((r) => r.json()).then((h) => { hostMounts = h.mounts; hostTable = h.stats; })
      : fetch("/host-mounts").then((r) => r.json()).then((m) => { hostMounts = m; });
    loads.push(scriptUrl ? fetch(scriptUrl).then((r) => r.text()) : null);
    const [jdk, wasmModule, , stored, pack, scriptText] = await Promise.all(loads);
    await mountsLoad;
    mark("loaded");
    toParent({ motuNrpProgress: { step: "jvm", bytes: spike.info.downloaded || 0, at: Math.round(performance.now()) } });
    if (mode === "restore") {
      if (!stored) throw new Error("no snapshot named " + key);
      snap = stored;
      spike.info.snapshotBytes = snap.data.byteLength;
      spike.info.memoryMB = Math.round(snap.byteLength / 1048576);
    }
    const script = scriptText ? scriptText.split("\n").filter((l) => l.trim() && !l.startsWith("!")) : [];
    const appFiles = mode === "restore" || !classes.length || q.get("classes") === "" ? [] : await Promise.all(classes.map(async (c) => {
      const r = await fetch("../../probes/classes/" + encodeURIComponent(c) + ".class");
      if (!r.ok) throw new Error("class " + c + ": " + r.status);
      return [c + ".class", new Uint8Array(await r.arrayBuffer())];
    }));
    mark("classes");

    const Module = {
      arguments: [...flags, main, ...args],
      thisProgram: JAVA_HOME + "/bin/java",
      print: line,
      printErr: (s) => { line(s); console.warn(s); },
      preRun: [() => {
        const FS = Module.FS;
        writeTree(FS, JAVA_HOME, jdk);
        mkdirp(FS, JAVA_HOME + "/bin");
        FS.writeFile(Module.thisProgram, "");
        FS.chmod(Module.thisProgram, 0o755);
        mkdirp(FS, APP);
        writeTree(FS, APP, appFiles);
        FS.chdir(APP);
        mkdirp(FS, "/home/java");
        Object.assign(Module.ENV, { HOME: "/home/java", USER: "java", LANG: "C.UTF-8" });
        if (pack) { writePackedFiles(FS, pack); hookHostLookups(FS); }
        if (snap) { mkdirp(FS, snap.js.cwd); restoreJsState(FS, snap.js); }
        // /dev/motu-frames: a renderer on the page transport (PAGE=1) writes its frames there, raw; the
        // answer that names one follows (frame "rgba" / "raw"), and gets the picture made here.
        WjasmFrames.frameDevice(FS, (f) => { rawFrames.set(f.seq, f); });
        WjasmFrames.glDevice(FS, () => {
          const yes = GL_WANTED && bitmaps && typeof Module._motu_webgl_arm === "function";
          // `wjasm-gl` = "raster" in this origin's storage: the pipeline's fallback without the GPU, to test it.
          let raster = false; try { raster = localStorage.getItem("wjasm-gl") === "raster"; } catch {}
          if (yes) Module._motu_webgl_arm(raster ? 2 : 1);
          spike.info.gl = yes;
          return yes;
        });
        if (script.length || BRIDGE) {
          // Live standard input (browser-jvm's stdin shim), FIONREAD answered from it. The standard
          // streams exist once FS.init has run (default devices: print and printErr still apply).
          if (!FS.getStream(0)) FS.init();
          const s0 = FS.getStream(0), tty = s0.stream_ops;
          s0.stream_ops = Object.assign({}, tty, {
            ioctl(stream, cmd, argp) {
              if (cmd === 0x541b) { new DataView(Module.wasmMemory.buffer).setInt32(argp, Module._jvm_stdin_available(), true); return 0; }
              return tty.ioctl(stream, cmd, argp);
            },
          });
          if (!snap) Module._jvm_stdin_attach();
        }
      }],
      onExit: (code) => finish(code),
      onAbort: (what) => finish(-1, "abort: " + what),
    };

    if (mode === "snapshot") {
      Module.onSnapshot = async () => {
        mark("snapshotTaken");
        const t = performance.now();
        const mem = capturePages(Module.wasmMemory);
        spike.info.scanMs = Math.round(performance.now() - t);
        const js = captureJsState(Module.FS);
        await idb("put", { byteLength: mem.byteLength, pages: mem.pages, data: mem.data, js }, key);
        spike.info.memoryMB = Math.round(mem.byteLength / 1048576);
        spike.info.storedMB = +(mem.data.byteLength / 1048576).toFixed(1);
        mark("snapshotStored");
        if (q.get("continue")) Module.snapContinue();
        else finish(0);
      };
    }

    if (mode === "restore") {
      Module.noInitialRun = true;
      Module.instantiateWasm = (imports, done) => {
        const memory = Object.values(imports).flatMap((m) => Object.values(m)).find((v) => v instanceof WebAssembly.Memory);
        const grow = snap.byteLength / PAGE - memory.buffer.byteLength / PAGE;
        if (grow > 0) memory.grow(grow);
        const mem = new Uint8Array(memory.buffer);
        snap.pages.forEach((p, i) => mem.set(snap.data.subarray(i * PAGE, (i + 1) * PAGE), p * PAGE));
        snap.data = null; // in linear memory now: let the copy go
        mark("memoryFilled");
        WebAssembly.instantiate(wasmModule, imports).then((instance) => {
          done({ exports: Object.assign({}, instance.exports, { __wasm_call_ctors: () => Module.snapRestoreRuntime() }) }, wasmModule);
        });
        return {};
      };
      Module.onRuntimeInitialized = () => {
        spike.info.threads = Module.snapResumeThreads();
        mark("resumed");
        if (BRIDGE) {
          // Each request goes in under a sequence number of this page's (the renderer has answered the
          // snapshot's own requests already), and its answers go back under the page's.
          const push = (text) => {
            const bytes = new TextEncoder().encode(text), inbox = Module._jvm_stdin_inbox();
            new Uint8Array(Module.wasmMemory.buffer, inbox, bytes.length).set(bytes);
            Module._jvm_stdin_push(bytes.length);
          };
          const theirs = new Map();
          let ours = 1000;
          // In order: an answer whose picture is being encoded holds back the ones after it.
          let inOrder = Promise.resolve(), picturesInOrder = Promise.resolve();
          onNrp = (m) => {
            if (!theirs.has(m.seq)) return;
            const { seq, type } = theirs.get(m.seq);
            if (m.type !== "event") theirs.delete(m.seq);
            const raw = m.type !== "event" && (m.frame === "rgba" || m.frame === "raw") ? rawFrames.get(m.seq) : null;
            const gl = m.type !== "event" && m.frame === "gl";
            if (raw) rawFrames.delete(m.seq);
            inOrder = inOrder
              .then(async () => {
                if (gl && pictures && type === "tick") {
                  // Its picture follows on its own (in order), when the render thread has drawn it.
                  const f = nextGlFrame(2000);
                  picturesInOrder = picturesInOrder.then(() => f).then((f) => {
                    if (f) toParent({ motuNrpPicture: { seq, width: f.width, height: f.height }, motuNrpBitmap: f.bitmap }, [f.bitmap]);
                  });
                  return toParent({ motuNrp: JSON.stringify({ ...m, frame: "follows", seq }) });
                }
                if (gl) {
                  const f = await nextGlFrame(2000);
                  if (f) return toParent({ motuNrp: JSON.stringify({ ...m, frame: "bitmap", width: f.width, height: f.height, seq }), motuNrpBitmap: f.bitmap }, [f.bitmap]);
                  return toParent({ motuNrp: JSON.stringify({ ...m, frame: "none", seq }) }); // the page keeps what it shows
                }
                if (raw && bitmaps) {
                  const bitmap = await bitmapOf(raw);
                  return toParent({ motuNrp: JSON.stringify({ ...m, frame: "bitmap", width: raw.width, height: raw.height, seq }), motuNrpBitmap: bitmap }, [bitmap]);
                }
                toParent({ motuNrp: JSON.stringify({ ...m, ...(raw ? await pngOf(raw) : {}), seq }) });
              })
              .catch((e) => toParent({ motuNrp: JSON.stringify({ type: "error", seq, code: 2, message: "WjASM: " + (e && e.message || e) }) }));
          };
          addEventListener("message", (e) => {
            if (e.source === window.parent && e.data?.motuNrpBitmaps === true) { bitmaps = true; pictures = e.data.motuNrpPictures === true; return; }
            if (e.source !== window.parent || typeof e.data?.motuNrp !== "string") return;
            const msg = JSON.parse(e.data.motuNrp);
            const s = ++ours;
            theirs.set(s, { seq: msg.seq, type: msg.type });
            push(JSON.stringify({ ...msg, seq: s }) + "\n");
          });
          toParent({ motuNrpProgress: { step: "screen", at: Math.round(performance.now()) } });
          toParent({ motuNrpReady: true });
          status("bridge: answering the page that framed this one");
          return;
        }
        if (script.length) {
          // One message at a time: the next once the renderer has answered (mark "seq<n>").
          let at = 0, waiting = null;
          spike.answers = [];
          const push = (text) => {
            const bytes = new TextEncoder().encode(text), inbox = Module._jvm_stdin_inbox();
            new Uint8Array(Module.wasmMemory.buffer, inbox, bytes.length).set(bytes);
            Module._jvm_stdin_push(bytes.length);
          };
          const next = () => {
            if (at >= script.length) return;
            const l = script[at++];
            waiting = JSON.parse(l).seq;
            push(l + "\n");
          };
          onNrp = (m) => {
            if (m.seq !== waiting) return;
            mark("seq" + m.seq);
            spike.answers.push(m);
            waiting = null;
            if (m.semantics) line("SEMANTICS seq " + m.seq + ": " + m.semantics.text.replace(/\n/g, " | "));
            if (m.png) {
              // Phase 4: the frame Skia drew (CPU raster, PNG in the reply) onto the page's canvas; mark
              // "frame<n>" once it is on screen, and hash the canvas pixels so restores compare by what shows.
              const seq = m.seq, png = m.png;
              delete m.png;
              (async () => {
                const bytes = Uint8Array.from(atob(png), (c) => c.charCodeAt(0));
                const bmp = await createImageBitmap(new Blob([bytes], { type: "image/png" }), { premultiplyAlpha: "none", colorSpaceConversion: "none" });
                const canvas = document.getElementById("frame");
                canvas.width = bmp.width; canvas.height = bmp.height;
                const ctx = canvas.getContext("2d", { willReadFrequently: true });
                ctx.drawImage(bmp, 0, 0);
                await new Promise(requestAnimationFrame);
                mark("frame" + seq);
                const px = ctx.getImageData(0, 0, bmp.width, bmp.height).data;
                const sha = Array.from(new Uint8Array(await crypto.subtle.digest("SHA-256", px)), (b) => b.toString(16).padStart(2, "0")).join("");
                (spike.frames = spike.frames || []).push({ seq, width: bmp.width, height: bmp.height, pngSha256: m.pngSha256, canvasSha256: sha });
              })().catch((e) => console.error(e));
            }
            next();
          };
          next();
        }
      };
    } else {
      Module.instantiateWasm = (imports, done) => {
        WebAssembly.instantiate(wasmModule, imports).then((instance) => done(instance, wasmModule));
        return {};
      };
    }
    status(mode + ": running");
    await createJava(Module);
  } catch (e) {
    console.error(e);
    finish(-1, e && e.errno !== undefined ? `ErrnoError ${e.errno} ${new Error().stack}` : String(e && e.stack || e));
  }
})();
