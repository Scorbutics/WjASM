// Put before java.js by chrome.js (GL_TRACE=1), so in every thread: what the WebGL contexts are asked, with errors. The
// calls of the first frames in full (a frame ends with readPixels, as rt/gles.inc's eglSwapBuffers does), then counts; and what
// takes more than SLOW ms, in a call or between two (from readPixels to the next: the frame's way to the app's Surface).
(function () {
  if (typeof OffscreenCanvas === "undefined") return;
  const FULL = 3, SLOW = 200, real = OffscreenCanvas.prototype.getContext;
  const log = (s) => console.log("[gl] " + s);
  OffscreenCanvas.prototype.getContext = function (kind, ...more) {
    const gl = real.call(this, kind, ...more);
    if (!gl || !/^webgl/.test(kind) || gl.traced) return gl;
    gl.traced = true;
    const names = new Map(), id = ((ctx) => () => "ctx" + ctx)(OffscreenCanvas.made = (OffscreenCanvas.made || 0) + 1);
    const ids = new WeakMap(); let next = 1, last = 0, before = "", frame = 0, lines = 0, counts = {};
    const show = (a) => {
      if (a === null || a === undefined) return String(a);
      if (typeof a === "number") return names.get(a) && a > 255 ? names.get(a) : String(a);
      if (a instanceof ArrayBuffer || ArrayBuffer.isView(a)) return a.constructor.name + "(" + (a.length ?? a.byteLength) + ")[" + Array.from(a.length ? a.subarray(0, 8) : []).join(" ") + "]";
      if (typeof a === "object") { if (!ids.has(a)) ids.set(a, a.constructor.name.replace("WebGL", "") + next++); return ids.get(a); }
      return JSON.stringify(a).slice(0, 2000);
    };
    for (const k in gl) if (typeof gl[k] === "number" && /^[A-Z]/.test(k) && !names.has(gl[k])) names.set(gl[k], k);
    const getError = gl.getError.bind(gl);
    for (const k in gl) {
      if (typeof gl[k] !== "function" || k === "getError") continue;
      const f = gl[k].bind(gl);
      gl[k] = (...a) => {
        const from = performance.now(), r = f(...a), e = getError(), to = performance.now();
        if (last && from - last > SLOW) log(`${id()} frame ${frame}: ${Math.round(from - last)} ms between ${before} and ${k}`);
        if (to - from > SLOW) log(`${id()} frame ${frame}: ${Math.round(to - from)} ms in ${k}`);
        last = to; before = k;
        counts[k] = (counts[k] || 0) + 1;
        if (e || (frame < FULL && lines++ < 1500 && !/^(get|is)/.test(k)) || /InfoLog/.test(k) && r || /get(Shader|Program)Parameter/.test(k) && r === false)
          log(`${id()} f${frame} ${k}(${a.map(show).join(", ")})${r === undefined ? "" : " -> " + show(r)}${e ? "  ERROR " + names.get(e) : ""}`);
        if (k === "readPixels") {
          const p = a[6]; let lit = 0, clear = 0, n = 0;
          if (p && p.length) for (let i = a[7] || 0, end = i + a[2] * a[3] * 4; i < end; i += 4 * 97) n++, lit += p[i] + p[i + 1] + p[i + 2] > 0, clear += p[i + 3] === 0;
          if (frame < FULL || frame % 60 === 0) log(`${id()} frame ${frame}: ${lit} of ${n} pixels lit, ${clear} transparent; ${JSON.stringify(counts)}`);
          frame++; counts = {};
        }
        return r;
      };
    }
    log(`${id()} created`);
    return gl;
  };
})();
