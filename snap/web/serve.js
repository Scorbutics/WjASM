#!/usr/bin/env node
// Static server for the spike, cross-origin isolated (SharedArrayBuffer needs
// COOP/COEP). Serves the spike directory: /snap/web/, /out/<build>/, /probes/; and, under /host/<absolute
// path>, byte ranges of the host files a restored JVM reads (only below the directories it mounts:
// JVM_MOUNTS, or the defaults below), for pages the packed files do not hold.
//   node snap/web/serve.js [port]
"use strict";
const http = require("http");
const fs = require("fs");
const path = require("path");

const ROOT = path.resolve(__dirname, "../..");
const PORT = Number(process.argv[2] || 8870);
const MOUNTS = (process.env.JVM_MOUNTS || `/mnt/dev/motu,/mnt/dev/motu-wasm-jvm,${require("os").homedir()}/.gradle,${require("os").homedir()}/.m2`)
  .split(",").filter(Boolean).map((r) => path.resolve(r) + "/");
const TYPES = { ".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm", ".gz": "application/octet-stream", ".class": "application/octet-stream", ".json": "application/json" };

http.createServer((req, res) => {
  const url = new URL(req.url, "http://x");
  const pathname = decodeURIComponent(url.pathname);
  const json = (code, body) => res.writeHead(code, { "Content-Type": "application/json", "Cross-Origin-Resource-Policy": "same-origin", "Cache-Control": "no-cache" }).end(JSON.stringify(body));
  // The mounted directories, and what is at a path below them: { dir, entries } or { size }, 404 if nothing.
  if (pathname === "/host-mounts") return json(200, MOUNTS.map((m) => m.slice(0, -1)));
  if (pathname.startsWith("/host-stat/")) {
    const f = path.resolve(pathname.slice("/host-stat".length));
    if (!MOUNTS.some((m) => (f + "/").startsWith(m))) return json(403, {});
    return fs.stat(f, (e, st) => {
      if (e) return json(404, {});
      if (!st.isDirectory()) return json(200, { size: st.size });
      // A directory comes with its entries, so the page can list it as the host does.
      fs.readdir(f, { withFileTypes: true }, (e2, ents) => {
        if (e2) return json(200, { dir: true, entries: [] });
        const entries = [];
        for (const d of ents) {
          try {
            const s2 = fs.statSync(path.join(f, d.name));
            entries.push(s2.isDirectory() ? { name: d.name, dir: true } : { name: d.name, size: s2.size });
          } catch { /* a dangling link: not listed */ }
        }
        json(200, { dir: true, entries });
      });
    });
  }
  const host = pathname.startsWith("/host/");
  const file = host ? path.resolve(pathname.slice("/host".length)) : path.join(ROOT, pathname);
  if (host ? !MOUNTS.some((m) => file.startsWith(m)) : !file.startsWith(ROOT)) { res.writeHead(403).end(); return; }
  fs.stat(file, (e, st) => {
    if (e || !st.isFile()) { res.writeHead(404).end(); return; }
    const headers = {
      "Content-Type": TYPES[path.extname(file)] || "application/octet-stream",
      "Accept-Ranges": "bytes",
      "Cross-Origin-Opener-Policy": "same-origin",
      "Cross-Origin-Embedder-Policy": "require-corp",
      "Cache-Control": "no-cache",
    };
    const range = /^bytes=(\d+)-(\d*)$/.exec(req.headers.range || "");
    if (range) {
      const start = +range[1], end = Math.min(st.size - 1, range[2] ? +range[2] : st.size - 1);
      if (start > end) { res.writeHead(416, { "Content-Range": `bytes */${st.size}` }).end(); return; }
      res.writeHead(206, Object.assign(headers, { "Content-Length": end - start + 1, "Content-Range": `bytes ${start}-${end}/${st.size}` }));
      fs.createReadStream(file, { start, end }).pipe(res);
      return;
    }
    res.writeHead(200, Object.assign(headers, { "Content-Length": st.size }));
    fs.createReadStream(file).pipe(res);
  });
}).listen(PORT, "127.0.0.1", () => console.log(`spike server on http://127.0.0.1:${PORT}/snap/web/`));
