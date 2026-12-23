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
  // instead of IndexedDB; &files=<url>: host files it needs (the pack of a recorded restore's reads).
  // &snapsplit=<part>,<total>: that snapshot in parts (fetchSnapshot).
  // &snaphash=<hex>, &jdkhash=<hex>: the snapshot's and jdk.bundle.gz's content hashes; what they decode to
  // is kept in OPFS and read back on the next load (`decoded`). &pool=<n>: workers made at start (default:
  // as many as the snapshot resumes threads, from its header; 0: the link's own number).
  const snapUrl = q.get("snap"), filesUrl = q.get("files");
  // &plugin=<url>: an ES module that drives the program (a renderer's protocol, a scripted session); its
  // default export (api) => hooks is called before anything is loaded:
  //   api   { q, mode, spike, mark, status, line, finish, push(text), Module (once made) }
  //         push: bytes into live standard input (browser-jvm's stdin shim)
  //   hooks { stdin: true for live standard input, progress(step, info) ("runtime", again with
  //         { kept: true } when the JDK was kept from an earlier visit; "jvm"), preRun(FS)
  //         (devices, files), hide(text) (true keeps a line off this page's log), line(text) (each line the
  //         program prints, once logged), restored() (the threads are back), fetched(bytes) (a host file's
  //         pages, asked for while the program waited), finish(code, error) }
  let hooks = {};

  const PAGE = 65536, WORK = "/work", APP = WORK + "/app", JAVA_HOME = "/jdk";
  const spike = (window.__spike = { mode, done: false, code: null, lines: [], marks: {}, info: {} });
  const mark = (name) => { spike.marks[name] = Math.round(performance.now()); };
  const status = (s) => { document.getElementById("status").textContent = s; };
  const outEl = document.getElementById("out");
  // The page shows the last OUT_LINES lines, written once a frame: appending each line to the element
  // made the browser lay all of it out again, and every call a thread proxies to this thread (a file
  // read, a write) waited behind that (60–90 ms). spike.lines keeps them all.
  const OUT_LINES = 500, shown = [];
  let outQueued = false;
  const showLines = () => { outQueued = false; outEl.textContent = shown.join("\n") + "\n"; };
  const line = (s) => {
    if (!(hooks.hide && hooks.hide(s))) {
      spike.lines.push(s);
      shown.push(s);
      if (shown.length > OUT_LINES) shown.splice(0, shown.length - OUT_LINES);
      if (!outQueued) { outQueued = true; requestAnimationFrame(showLines); }
    }
    if (!spike.marks.firstLine) mark("firstLine");
    if (hooks.line) { try { hooks.line(s); } catch (e) { console.error(e); } }
  };
  const finish = (code, error) => {
    spike.code = code; spike.error = error || null; spike.done = true; mark("done");
    // A restore that failed on what OPFS gave it: those copies go, and the next load fetches (`decoded`).
    if (error) try { if (spike.info.snapFrom === "opfs" || spike.info.jdkFrom === "opfs") void decoded.drop(); } catch { /* not made yet */ }
    if (hooks.finish) { try { hooks.finish(code, error); } catch (e) { console.error(e); } }
    status(`${mode}: ${error ? "error: " + error : "exit " + code} — ` + Object.entries(spike.marks).map(([k, v]) => `${k} ${v} ms`).join(", "));
  };
  window.addEventListener("error", (e) => { if (!spike.done) finish(-1, String(e.message)); });
  window.addEventListener("unhandledrejection", (e) => { if (!spike.done) finish(-1, e.reason && e.reason.errno !== undefined ? `ErrnoError ${e.reason.errno}` : String(e.reason && e.reason.stack || e.reason)); });

  const api = { q, mode, spike, mark, status, line, finish, Module: null };
  api.push = (text) => {
    const Module = api.Module, bytes = new TextEncoder().encode(text), inbox = Module._jvm_stdin_inbox() >>> 0; // pointers: unsigned (above 2 GB)
    // The inbox holds jvm_stdin_inbox_size() bytes, and each push copies it out: a longer text goes in
    // pieces, as the Node runner's push does (a 259 MB file picked in a lagoon overwrote the JVM's memory).
    const size = Module._jvm_stdin_inbox_size();
    for (let i = 0; i < bytes.length; i += size) {
      const chunk = bytes.subarray(i, i + size);
      new Uint8Array(Module.wasmMemory.buffer, inbox, chunk.length).set(chunk);
      Module._jvm_stdin_push(chunk.length);
    }
  };
  if (q.get("plugin")) {
    try { hooks = (await import(new URL(q.get("plugin"), location.href))).default(api) || {}; }
    catch (e) { finish(-1, "plugin " + q.get("plugin") + ": " + (e && e.message || e)); return; }
  }
  const progress = (step, info) => { if (hooks.progress) hooks.progress(step, info || {}); };
  // After the plugin: a page that frames this one learns why it stopped.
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

  async function fetchBytes(url) {
    const r = await fetch(url);
    if (!r.ok) throw new Error(url + ": " + r.status);
    spike.info.downloaded = (spike.info.downloaded || 0) + Number(r.headers.get("content-length") || 0);
    const body = url.endsWith(".gz") ? r.body.pipeThrough(new DecompressionStream("gzip")) : r.body;
    return new Uint8Array(await new Response(body).arrayBuffer());
  }
  // DECODED COPIES. &snaphash=<hex> (the whole snapshot's content) and &jdkhash=<hex> (jdk.bundle.gz's),
  // as whoever staged the page hashed them: given, the bytes they decode to are kept in this origin's private
  // file system (OPFS) and read from there next time. Read back from the HTTP cache, a compressed snapshot is
  // decoded again on every load (about 2 s for 335 MB of brotli parts, 360 ms to gunzip the JDK); from OPFS
  // it is a copy (about 0.2 s, 65 ms). Keyed by content, never by address: a hash names one content. The
  // KEEP most recently used entries of each kind stay. Without a hash, without OPFS, or when anything about
  // it fails (quota, a part missing or of the wrong size), the page fetches as before.
  const decoded = (() => {
    const KEEP = 2;
    let dirP = null;
    const dir = () => (dirP ??= (navigator.storage && navigator.storage.getDirectory
      ? navigator.storage.getDirectory().then((r) => r.getDirectoryHandle("wjasm-decoded", { create: true }))
      : Promise.reject(new Error("no OPFS"))).catch(() => null));
    const writeFile = async (d, name, bytes) => {
      const w = await (await d.getFileHandle(name, { create: true })).createWritable();
      await w.write(bytes);
      await w.close();
    };
    return {
      // The entry's parts, each of the size asked for, or null.
      async read(name, sizes) {
        try {
          const d = await dir();
          if (!d) return null;
          const e = await d.getDirectoryHandle(name);
          await e.getFileHandle("complete"); // written last: an entry cut short is not one
          const parts = await Promise.all(sizes.map(async (size, i) => {
            const f = await (await e.getFileHandle(String(i))).getFile();
            if (size != null && f.size !== size) throw new Error("size");
            return new Uint8Array(await f.arrayBuffer());
          }));
          void writeFile(e, "used", String(Date.now())).catch(() => {});
          return parts;
        } catch { return null; }
      },
      // This page's entries (its hashes), all of them.
      async drop() {
        const d = await dir();
        if (!d) return;
        for (const name of ["snap-" + q.get("snaphash"), "jdk-" + q.get("jdkhash")]) await d.removeEntry(name, { recursive: true }).catch(() => {});
      },
      // Kept in the background: the page never waits for it.
      async write(name, parts) {
        let d = null;
        try {
          d = await dir();
          if (!d) return;
          const e = await d.getDirectoryHandle(name, { create: true });
          for (let i = 0; i < parts.length; i++) await writeFile(e, String(i), parts[i]);
          await writeFile(e, "used", String(Date.now()));
          await writeFile(e, "complete", "");
          // The older entries of this kind beyond KEEP go.
          const kind = name.slice(0, name.indexOf("-") + 1), found = [];
          for await (const [n, h] of d.entries()) {
            if (h.kind !== "directory" || !n.startsWith(kind)) continue;
            let used = 0;
            try { used = Number(await (await (await h.getFileHandle("used")).getFile()).text()) || 0; } catch { /* unfinished */ }
            found.push([n, used]);
          }
          found.sort((a, b) => b[1] - a[1]);
          for (const [n] of found.slice(KEEP)) await d.removeEntry(n, { recursive: true }).catch(() => {});
        } catch (err) {
          spike.info.decodedCacheError = String(err && err.message || err);
          if (d) await d.removeEntry(name, { recursive: true }).catch(() => {}); // not a half entry
        }
      },
    };
  })();
  // &snapsplit=<part>,<total>: the snapshot as <snap>.0, <snap>.1, … of <part> bytes each (the last one
  // shorter), fetched together, each written in place: a browser caches pieces of that size where it
  // would not keep one file of hundreds of MB, and the whole is never held twice.
  // onHead(header): the snapshot's header, as soon as its first part is here (the rest may still be coming).
  async function fetchSnapshot(url, onHead = () => {}) {
    const headOf = (b) => { try { onHead(parseHead(b, "SNAP").header); } catch { onHead({}); } };
    const split = q.get("snapsplit"), hash = q.get("snaphash"), name = "snap-" + hash;
    if (!split) {
      if (hash) { const c = await decoded.read(name, [null]); if (c) { spike.info.snapFrom = "opfs"; headOf(c[0]); return c[0]; } }
      const b = await fetchBytes(url);
      headOf(b);
      if (hash) void decoded.write(name, [b]);
      return b;
    }
    const [part, total] = split.split(",").map(Number);
    if (!(part > 0 && total > 0)) throw new Error("snapsplit: <part bytes>,<total bytes>, not " + split);
    const sizes = Array.from({ length: Math.ceil(total / part) }, (_, i) => Math.min(part, total - i * part));
    const whole = new Uint8Array(total);
    const kept = hash ? await decoded.read(name, sizes) : null;
    if (kept) {
      headOf(kept[0]);
      kept.forEach((b, i) => whole.set(b, i * part));
      spike.info.snapFrom = "opfs";
      return whole;
    }
    await Promise.all(sizes.map(async (want, i) => {
      const b = await fetchBytes(url + "." + i);
      if (b.length !== want) throw new Error(url + "." + i + ": " + b.length + " bytes, not " + want);
      if (i === 0) headOf(b);
      whole.set(b, i * part);
    }));
    if (hash) void decoded.write(name, sizes.map((size, i) => whole.subarray(i * part, i * part + size)));
    return whole;
  }
  // The JDK's files: from the decoded copy when &jdkhash names one (see `decoded`), else fetched and unpacked.
  async function fetchJdk(url) {
    const hash = q.get("jdkhash");
    if (!hash) return JvmHost.fetchBundle(url);
    const kept = await decoded.read("jdk-" + hash, [null]);
    if (kept) { spike.info.jdkFrom = "opfs"; progress("runtime", { kept: true }); return JvmHost.parseBundle(kept[0].buffer); }
    const bytes = await fetchBytes(url);
    await decoded.write("jdk-" + hash, [bytes]); // awaited: the file system takes these bytes as they are
    return JvmHost.parseBundle(bytes.buffer);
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
    return { byteLength: header.byteLength, pages: header.pages, jitGroups: header.jitGroups || [], data, js: Object.assign({}, header.js, { work: dec(header.js.work), tmp: dec(header.js.tmp) }) };
  }
  // Each packed file at its full size, backed by the pages a recorded restore read (as Emscripten's
  // createLazyFile builds a node). A page the pack lacks is fetched then, synchronously, from the
  // server's /host/ route (file reads are proxied to this, the page's main thread, where a synchronous
  // request is still allowed), MISS_PAGES at a time (&misskb=<KB>). Failing it instead (EIO) is not safe: a class loader
  // that meets an I/O error may treat the class as absent and go on, and the renderer then misbehaves
  // with no exception at all (Phase 5: Chrome's `frames` benchmark, restored with the `after` pack).
  const HOST = q.get("host") || "/host"; // &host=<url prefix>: where /host/<path> pages are served
  const MISS_PAGES = Math.max(1, Math.round(Number(q.get("misskb") || 256) / 4)); // pages of 4 KB per request
  // Every page read that the pack lacked, in order: what a recorded session adds to the pack or to &ahead's list.
  spike.missed = [];
  // &ahead=<url>: the pages likely to be read next, fetched in the background once the program runs (ahead.js).
  let ahead = null;
  async function fetchAhead(url) {
    if (navigator.connection && navigator.connection.saveData) { spike.info.ahead = "off: this browser saves data"; return; }
    try {
      const r = await fetch(url);
      if (!r.ok) throw new Error("HTTP " + r.status);
      ahead = HostAhead.start(await r.json(), r.url, { asked: (n) => { if (hooks.fetched) hooks.fetched(n); } });
      spike.info.ahead = ahead.info;
    } catch (e) { console.warn("ahead: " + (e && e.message || e)); } // only slower without
  }
  spike.info.missedPages = 0; spike.info.missFetches = 0; spike.info.missMs = 0;
  function fetchPages(path, size, first, count = MISS_PAGES) {
    const t = performance.now();
    const start = first * 4096, end = Math.min(size, start + count * 4096) - 1;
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
    if (hooks.fetched) hooks.fetched(bytes.length);
    return bytes;
  }
  // A host file at its full size, backed by `pages` (page number -> 4 KB) and filled on demand.
  function sparseFile(FS, f, pages) {
    const dir = f.path.slice(0, f.path.lastIndexOf("/")) || "/", name = f.path.slice(dir.length + 1);
    // As writeTree: the directory looked up once, the file made by its mknod (FS.createFile's read-only
    // file, 0o555), without parsing the path again (~1.5 ms a file, deep in a build cache, otherwise).
    const parent = dirNode(FS, dir);
    const node = memfsDir(parent) && name && !Object.prototype.hasOwnProperty.call(parent.contents, name)
      ? parent.node_ops.mknod(parent, name, 0o100555, 0)
      : FS.createFile(dir, name, { isDevice: false }, true, false);
    node.contents = { length: f.size, sparse: true };
    Object.defineProperties(node, { usedBytes: { get: () => f.size } });
    const ops = Object.assign({}, node.stream_ops);
    ops.read = (stream, buffer, offset, length, position) => {
      const end = Math.min(f.size, position + length);
      for (let p = position; p < end;) {
        const pg = Math.floor(p / 4096);
        let page = pages.get(pg);
        if (!page) {
          spike.missed.push([f.path, pg]);
          page = ahead && ahead.page(f.path, pg);
          if (page) pages.set(pg, page);
        }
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
      const slash = f.path.lastIndexOf("/"), parent = dirNode(FS, f.path.slice(0, slash) || "/");
      const there = memfsDir(parent)
        ? Object.prototype.hasOwnProperty.call(parent.contents, f.path.slice(slash + 1)) : FS.analyzePath(f.path).exists;
      if (there) { console.warn("packed file already there: " + f.path); continue; }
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
  // Many files at once (the JDK's thousands): each directory looked up once, and in a MEMFS directory each
  // new file made by the directory's own mknod — what FS.writeFile does once it has parsed the path — with
  // the bytes as its storage (canOwn). Parsing every path and every component of it took ~0.4 s of a
  // restore's main thread. A file already there, or a directory of another file system, as before.
  const dirNodes = new Map();
  const memfsDir = (n) => n.contents && typeof n.contents === "object" && !ArrayBuffer.isView(n.contents);
  // A directory's node, made from its parent's: one step for each new directory (a build cache keeps almost
  // every file in a directory of its own, and mkdirp resolves every prefix of the path again). A mount
  // point gives the root mounted there; anything else (a link, another file system) goes through mkdirp.
  // Kept only while preRun writes (cleared after it).
  const dirNode = (FS, p) => {
    let n = dirNodes.get(p);
    if (n) return n;
    const slash = p.lastIndexOf("/"), name = p.slice(slash + 1);
    if (slash >= 0 && name && name !== "." && name !== "..") {
      const parent = dirNode(FS, p.slice(0, slash) || "/");
      if (memfsDir(parent)) {
        let child = Object.prototype.hasOwnProperty.call(parent.contents, name) ? parent.contents[name] : parent.node_ops.mknod(parent, name, 0o40777, 0);
        if (FS.isMountpoint(child)) child = child.mounted.root;
        if (FS.isDir(child.mode)) n = child;
      }
    }
    if (!n) { mkdirp(FS, p); n = FS.lookupPath(p, { follow: true }).node; }
    dirNodes.set(p, n);
    return n;
  };
  const writeTree = (FS, dir, files) => {
    for (const [rel, data] of files) {
      const p = dir + "/" + rel, slash = p.lastIndexOf("/"), name = p.slice(slash + 1);
      const parent = dirNode(FS, p.slice(0, slash) || "/");
      if (memfsDir(parent) && name && name !== "." && name !== ".." && !Object.prototype.hasOwnProperty.call(parent.contents, name)) {
        const node = parent.node_ops.mknod(parent, name, 0o100666, 0);
        node.contents = data;
        node.usedBytes = data.length;
      } else FS.writeFile(p, data, { canOwn: true });
    }
  };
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
    const pipes = SnapPipes.pipeState();
    for (const s of FS.streams) if (s && s.fd > 2 && !pipes.takes(s)) streams.push({ fd: s.fd, path: s.path, flags: s.flags, position: s.position });
    return { streams, pipes: pipes.taken((d) => btoa(Array.from(d, (c) => String.fromCharCode(c)).join(""))), work: readTree(FS, WORK), tmp: readTree(FS, "/tmp"), cwd: FS.cwd() };
  }
  function restoreJsState(Module, js) {
    const FS = Module.FS;
    writeTree(FS, WORK, js.work);
    writeTree(FS, "/tmp", js.tmp);
    for (const { fd, path, flags, position } of js.streams) {
      let s;
      try { s = FS.open(path, flags & ~(0o100 | 0o1000)); }
      catch (e) { throw new Error(`the snapshot had ${path} open, and this page cannot open it (errno ${e && e.errno}): is its folder served?`); }
      if (s.fd !== fd) { FS.closeStream(s.fd); s.fd = fd; FS.streams[fd] = s; }
      s.position = position;
    }
    SnapPipes.restorePipes(Module, js.pipes, (d) => Uint8Array.from(atob(d), (c) => c.charCodeAt(0)));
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
    progress("runtime");
    let snap = null, jdk, wasmModule, stored, pack, appFiles = [];
    // A restore makes the program (its workers: the script, each) while the rest loads, once it knows from
    // the snapshot's first bytes how many threads it resumes (see pthreadPoolSize below).
    let headSeen;
    const head = new Promise((r) => { headSeen = r; });
    const scriptLoad = loadScript(site + "/java.js");
    const loads = [
      fetchJdk(site + "/jdk.bundle.gz"),
      WebAssembly.compileStreaming(fetch(site + "/java.wasm")),
      scriptLoad,
    ];
    if (mode === "restore") loads.push(snapUrl ? fetchSnapshot(snapUrl, headSeen).then(fromNodeSnapshot) : idb("get", key).then((s) => { headSeen({}); return s; }));
    loads.push(filesUrl ? fetchBytes(filesUrl).then((b) => parseHead(b, "FILS")) : null);
    const hostUrl = q.get("hoststat");
    const mountsLoad = !filesUrl ? null : hostUrl
      ? fetch(hostUrl).then((r) => r.json()).then((h) => { hostMounts = h.mounts; hostTable = h.stats; })
      : fetch("/host-mounts").then((r) => r.json()).then((m) => { hostMounts = m; });
    const loaded = (async () => {
      [jdk, wasmModule, , stored, pack] = await Promise.all(loads);
      await mountsLoad;
      mark("loaded");
      progress("jvm", { bytes: spike.info.downloaded || 0 });
      if (mode === "restore") {
        if (!stored) throw new Error("no snapshot named " + key);
        snap = stored;
        spike.info.snapshotBytes = snap.data.byteLength;
        spike.info.memoryMB = Math.round(snap.byteLength / 1048576);
      }
      appFiles = mode === "restore" || !classes.length || q.get("classes") === "" ? [] : await Promise.all(classes.map(async (c) => {
        const r = await fetch("../../probes/classes/" + encodeURIComponent(c) + ".class");
        if (!r.ok) throw new Error("class " + c + ": " + r.status);
        return [c + ".class", new Uint8Array(await r.arrayBuffer())];
      }));
      mark("classes");
    })();
    let header = {};
    if (mode === "restore") {
      // Whichever comes first: the script and the header, or the end of loading (or its failure).
      await Promise.race([Promise.all([scriptLoad, head]).then(([, h]) => { header = h || {}; }), loaded]);
    } else await loaded;

    const Module = {
      // As many workers ready as the snapshot has threads to resume: each one the pool lacks started at the
      // resume, script and program loaded on the way to the first answer (snap/patch-glue.js).
      // &pool=<n>: that many instead (0: the link's own number).
      ...(q.has("pool") ? (Number(q.get("pool")) > 0 ? { pthreadPoolSize: Number(q.get("pool")) } : {})
        : Number(header.threads) > 0 ? { pthreadPoolSize: Number(header.threads) } : {}),
      arguments: [...flags, main, ...args],
      thisProgram: JAVA_HOME + "/bin/java",
      print: line,
      printErr: (s) => { line(s); console.warn(s); },
      preRun: [() => {
        const FS = Module.FS, preRunAt = performance.now();
        writeTree(FS, JAVA_HOME, jdk);
        const jdkAt = performance.now();
        mkdirp(FS, JAVA_HOME + "/bin");
        FS.writeFile(Module.thisProgram, "");
        FS.chmod(Module.thisProgram, 0o755);
        mkdirp(FS, APP);
        writeTree(FS, APP, appFiles);
        FS.chdir(APP);
        mkdirp(FS, "/home/java");
        Object.assign(Module.ENV, { HOME: "/home/java", USER: "java", LANG: "C.UTF-8" });
        const packAt = performance.now();
        if (pack) { writePackedFiles(FS, pack); hookHostLookups(FS); }
        const jsAt = performance.now();
        if (snap) { mkdirp(FS, snap.js.cwd); restoreJsState(Module, snap.js); }
        // The trees above, written: the JDK's, the host files packed, what the snapshot kept in JS.
        spike.info.filesMs = [jdkAt - preRunAt, jsAt - packAt, performance.now() - jsAt].map(Math.round);
        dirNodes.clear();
        if (hooks.preRun) hooks.preRun(FS);
        if (hooks.stdin) {
          // Live standard input (browser-jvm's stdin shim), FIONREAD answered from it. The standard
          // streams exist once FS.init has run (default devices: print and printErr still apply).
          if (!FS.getStream(0)) FS.init();
          const s0 = FS.getStream(0), tty = s0.stream_ops;
          s0.stream_ops = Object.assign({}, tty, {
            ioctl(stream, cmd, argp) {
              if (cmd === 0x541b) { new DataView(Module.wasmMemory.buffer).setInt32(argp >>> 0, Module._jvm_stdin_available(), true); return 0; }
              return tty.ioctl(stream, cmd, argp);
            },
          });
          if (!snap) Module._jvm_stdin_attach();
        }
      }],
      onExit: (code) => finish(code),
      onAbort: (what) => finish(-1, "abort: " + what),
    };
    api.Module = Module;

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
        Module.snapImports = imports; // restorePipes
        loaded.then(() => instantiate(imports, done)).catch((e) => { console.error(e); finish(-1, String(e && e.stack || e)); });
        return {};
      };
      const instantiate = (imports, done) => {
        const memory = Object.values(imports).flatMap((m) => Object.values(m)).find((v) => v instanceof WebAssembly.Memory);
        const grow = snap.byteLength / PAGE - memory.buffer.byteLength / PAGE;
        if (grow > 0) memory.grow(grow);
        const mem = new Uint8Array(memory.buffer);
        snap.pages.forEach((p, i) => mem.set(snap.data.subarray(i * PAGE, (i + 1) * PAGE), p * PAGE));
        snap.data = null; // in linear memory now: let the copy go
        mark("memoryFilled");
        WebAssembly.instantiate(wasmModule, imports).then(async (instance) => {
          // Separate modules the program had loaded (dlopen), compiled now: not synchronously at start.
          if (instance.exports.snap_dsos_addr && Module.snapPrecompileDsos) {
            const r = await Module.snapPrecompileDsos(instance.exports, memory, snap.jitGroups);
            if (r.count) { mark("modulesCompiled"); spike.info.modules = r; }
          }
          done({ exports: Object.assign({}, instance.exports, { __wasm_call_ctors: () => Module.snapRestoreRuntime() }) }, wasmModule);
        }).catch((e) => { console.error(e); finish(-1, String(e && e.stack || e)); });
      };
      Module.onRuntimeInitialized = async () => {
        // The program's libraries on this thread, before the threads that call into them resume.
        if (Module.snapDlsyncAsync && spike.info.modules?.count) { await Module.snapDlsyncAsync(); mark("modulesLoaded"); }
        spike.info.threads = Module.snapResumeThreads();
        mark("resumed");
        if (hooks.restored) hooks.restored();
        if (q.get("ahead")) void fetchAhead(q.get("ahead"));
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
