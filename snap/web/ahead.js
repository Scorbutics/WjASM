// Host files fetched AHEAD of need, for a restored program (snap-web.js, &ahead=<url>): in the background, several
// parts at a time, in the order the list gives, so that a file read finds them here instead of asking the server
// for a few pages while the whole program waits.
//
// This one file is both sides:
//   on the page     HostAhead.start(list, base, options) -> { page(path, n), info }
//   in its worker   the fetching. It writes into shared memory, so the page sees a part arrive even while its own
//                   thread is held by a synchronous file read (no message would reach it then).
//
// The list: { files: [{ path, size }], parts: [{ url, runs: [[file, first page, pages], …] }] }: a part is a file of
// its own, those runs of 4 KB pages one after the other (the end of a file filled with zeros). Files of their own,
// not ranges of the host's: a browser asks for ranges of one address one after the other, whatever the page wants,
// and would not keep them for the next visit without that. Whoever stages the page writes them.
"use strict";
(function (root) {
  const PG = 4096, WAITING = 0, COMING = 1, HERE = 2, FAILED = 3;

  if (typeof WorkerGlobalScope !== "undefined" && root instanceof WorkerGlobalScope) {
    let job, queue;
    const pull = async (i) => {
      const r = await fetch(new URL(job.parts[i].url, job.base)), size = job.sizes[i];
      if (!r.ok) { r.body?.cancel(); throw Object.assign(new Error("HTTP " + r.status), { final: true }); }
      const to = new Uint8Array(job.data, job.at[i], size), reader = r.body.getReader();
      let got = 0;
      for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        if (got + value.length > size) throw new Error("longer than the list says");
        to.set(value, got);
        got += value.length;
        Atomics.add(job.state, 0, value.length); // "bytes are coming", to a page that waits
      }
      if (got !== size) throw new Error(`${got} bytes, not ${size}`);
    };
    const lane = async () => {
      while (queue.length) {
        const i = queue.shift();
        if (Atomics.compareExchange(job.state, i + 1, WAITING, COMING) !== WAITING) continue; // the page took it
        for (let tries = 2; ;) {
          try { await pull(i); Atomics.store(job.state, i + 1, HERE); break; } catch (e) {
            if (!e.final && --tries) continue;
            Atomics.store(job.state, i + 1, FAILED); // the page asks for its pages itself
            break;
          }
        }
      }
    };
    root.onmessage = ({ data }) => {
      job = data;
      queue = job.parts.map((_, i) => i);
      Promise.all(Array.from({ length: job.parallel }, lane)).then(() => root.postMessage("done"));
    };
    return;
  }

  const script = document.currentScript && document.currentScript.src;
  root.HostAhead = {
    start(list, base, { parallel = 6, patience = 2500, asked = () => {} } = {}) {
      const at = [], sizes = [], byPath = new Map();
      let bytes = 0;
      list.parts.forEach(({ runs }, part) => {
        at.push(bytes);
        for (const [f, first, pages] of runs) {
          const path = list.files[f].path;
          if (!byPath.has(path)) byPath.set(path, []);
          byPath.get(path).push({ part, first, pages, at: bytes });
          bytes += pages * PG;
        }
        sizes.push(bytes - at[part]);
      });
      for (const l of byPath.values()) l.sort((a, b) => a.first - b.first);
      const data = new SharedArrayBuffer(bytes), state = new Int32Array(new SharedArrayBuffer(4 * (list.parts.length + 1)));
      const info = { bytes, parts: list.parts.length, served: 0, waits: 0, waitMs: 0, asked: 0, doneAt: null };
      const worker = new Worker(script);
      worker.onmessage = () => { info.doneAt = Math.round(performance.now()); worker.terminate(); };
      // The worker did not start: nothing is on its way, and each part is asked for when it is needed.
      worker.onerror = (e) => { console.warn("ahead: " + e.message); for (let i = 1; i < state.length; i++) Atomics.compareExchange(state, i, COMING, FAILED); };
      worker.postMessage({ parts: list.parts, base, at, sizes, data, state, parallel });
      let canWait = true;
      // A part not begun yet, asked for here and now (a page's own thread gets text only from such a request).
      const ask = (i) => {
        const x = new XMLHttpRequest();
        x.open("GET", new URL(list.parts[i].url, base), false);
        x.overrideMimeType("text/plain; charset=x-user-defined");
        x.send();
        const text = x.responseText;
        if (x.status !== 200 || text.length !== sizes[i]) throw new Error(`HTTP ${x.status}, ${text.length} bytes of ${sizes[i]}`);
        const to = new Uint8Array(data, at[i], sizes[i]);
        for (let k = 0; k < to.length; k++) to[k] = text.charCodeAt(k) & 0xff;
        info.asked++;
        asked(sizes[i]);
      };
      const find = (path, n) => {
        const l = byPath.get(path);
        if (!l) return null;
        let lo = 0, hi = l.length - 1;
        while (lo < hi) { const m = (lo + hi + 1) >> 1; if (l[m].first <= n) lo = m; else hi = m - 1; }
        return n >= l[lo].first && n < l[lo].first + l[lo].pages ? l[lo] : null;
      };
      return {
        info,
        // Page n of a file, or null: not listed, or it could not be had this way.
        page(path, n) {
          const b = find(path, n);
          if (!b) return null;
          const s = b.part + 1;
          if (Atomics.load(state, s) === COMING && canWait) {
            // This thread may not sleep (the page's own), and nothing else runs on it during a synchronous read
            // anyway. A browser that needs this very thread to deliver the worker's bytes never moves on: after
            // `patience` with no byte the page asks by itself, and does not wait that way again.
            const t = performance.now();
            for (let seen = Atomics.load(state, 0), since = t; Atomics.load(state, s) === COMING;) {
              const now = performance.now(), bytes = Atomics.load(state, 0);
              if (bytes !== seen) { seen = bytes; since = now; } else if (now - since > patience) { canWait = false; break; }
            }
            info.waits++; info.waitMs += Math.round(performance.now() - t);
          }
          if (Atomics.compareExchange(state, s, WAITING, COMING) === WAITING) {
            try { ask(b.part); Atomics.store(state, s, HERE); }
            catch (e) { console.warn(`ahead: ${list.parts[b.part].url}: ${e.message}`); Atomics.store(state, s, FAILED); }
          }
          if (Atomics.load(state, s) !== HERE) return null;
          info.served++;
          return new Uint8Array(data, b.at + (n - b.first) * PG, PG);
        },
      };
    },
  };
})(self);
