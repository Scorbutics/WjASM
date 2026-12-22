// Pipes in a snapshot (java.nio Pipe, a Selector's wake-up): Emscripten keeps one in JS (PIPEFS), with no path
// to open again. What is in flight and which descriptors are on which end are kept; a restore makes the pipe
// anew with the runtime's own pipe2 and gives the descriptors their numbers back. For Node (jvm-node.js)
// and the page (snap-web.js, as `SnapPipes`).
"use strict";
(function (root) {
  const WRONLY = 1, ACCMODE = 3;

  function pipeState() {
    const seen = new Map(); // PIPEFS's pipe -> what is kept of it
    return {
      // Whether [s] is an end of a pipe, noted then.
      takes(s) {
        const pipe = s.node && s.node.pipe;
        if (!pipe) return false;
        if (!seen.has(pipe)) seen.set(pipe, { ends: [] });
        seen.get(pipe).ends.push({ fd: s.fd, flags: s.flags });
        return true;
      },
      taken(encode) {
        return [...seen].map(([pipe, kept]) => {
          const parts = (pipe.buckets || []).map((b) => b.buffer.slice(b.roffset, b.offset));
          const data = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
          parts.reduce((at, p) => (data.set(p, at), at + p.length), 0);
          return { ends: kept.ends, data: encode(data) };
        });
      },
    };
  }

  // Module.snapImports: what instantiateWasm was given. After the files: their numbers are taken by then.
  function restorePipes(Module, pipes, decode) {
    if (!pipes || !pipes.length) return;
    const FS = Module.FS;
    const pipe2 = Object.values(Module.snapImports).map((m) => m.__syscall_pipe2).find(Boolean);
    if (!pipe2) throw new Error("the snapshot has a pipe open, and this runtime has no pipe2");
    const at = 1024, words = () => new Int32Array(Module.wasmMemory.buffer, at, 2); // borrowed: put back below
    for (const { ends, data } of pipes) {
      const was = [...words()];
      const r = pipe2(at, 0);
      const fds = [...words()];
      words().set(was);
      if (r !== 0) throw new Error(`the snapshot's pipe could not be made again (${r})`);
      // The new descriptors out of the way: their numbers may be the ones asked for.
      const [reader, writer] = fds.map((fd, i) => {
        const s = FS.streams[fd];
        FS.closeStream(fd);
        s.fd = FS.MAX_OPEN_FDS - 1 - i;
        return (FS.streams[s.fd] = s);
      });
      const bytes = decode(data);
      if (bytes.length) FS.write(writer, bytes, 0, bytes.length);
      for (const { fd, flags } of ends) FS.dupStream((flags & ACCMODE) === WRONLY ? writer : reader, fd).flags = flags;
      // An end nobody held then is closed now, as it was.
      FS.close(reader);
      FS.close(writer);
    }
  }

  const api = { pipeState, restorePipes };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  else root.SnapPipes = api;
})(typeof self !== "undefined" ? self : globalThis);
