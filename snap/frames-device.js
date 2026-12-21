// /dev/motu-frames: where the renderer's page transport (motu wjasm/robo/page-patches PageBridge.java, PAGE=1) writes
// its frames, raw. Registered by the Node runner (snap/jvm-node.js) and by the page (snap/web/snap-web.js)
// before the JVM runs or resumes. A write reaches this JS synchronously (Emscripten runs file system calls
// on the main thread); the bytes are copied out of the JVM's memory at once.
//
// A record: "MFRM" kind seq width height length (little-endian 32-bit ints), then `length` bytes of
// pixels, 4 per pixel, B G R A in memory. Kind 1: a picture a reply names (unpremultiplied); 2 and 3: a
// live frame (premultiplied, the window is opaque). A record may come in several writes.
(function (root) {
  "use strict";
  const MAGIC = 0x4d52464d, HEAD = 24;

  function frameDevice(FS, onFrame) {
    let pending = null; // bytes of a record not complete yet
    const take = (bytes) => {
      let at = 0;
      while (bytes.length - at >= HEAD) {
        const v = new DataView(bytes.buffer, bytes.byteOffset + at);
        if (v.getUint32(0, true) !== MAGIC) throw new Error("/dev/motu-frames: not a frame record");
        const n = v.getUint32(20, true);
        if (bytes.length - at < HEAD + n) break;
        onFrame({ kind: v.getUint32(4, true), seq: v.getInt32(8, true), width: v.getUint32(12, true), height: v.getUint32(16, true),
          pixels: bytes.subarray(at + HEAD, at + HEAD + n) });
        at += HEAD + n;
      }
      pending = at < bytes.length ? bytes.slice(at) : null;
    };
    const dev = FS.makedev(64, 7);
    FS.registerDevice(dev, {
      read: () => 0,
      write(stream, buffer, offset, length) {
        // A copy: `buffer` is the JVM's own memory.
        const chunk = new Uint8Array(buffer.buffer, buffer.byteOffset + offset, length).slice();
        if (!pending) take(chunk);
        else {
          const all = new Uint8Array(pending.length + chunk.length);
          all.set(pending);
          all.set(chunk, pending.length);
          take(all);
        }
        return length;
      },
    });
    if (!FS.analyzePath("/dev").exists) FS.mkdir("/dev");
    if (!FS.analyzePath("/dev/motu-frames").exists) FS.mkdev("/dev/motu-frames", dev);
  }

  // /dev/motu-gl: asked by the renderer (PageBridge.liveOnCanvas) just before it makes the live view's
  // renderer. One byte, "1" when that renderer draws on the GPU (motu aosp-wasm/gl/SkiaWebGLOffscreen.cpp), else
  // "0"; `ask` decides, and arms the pipeline when it says yes (the next renderer made takes it).
  function glDevice(FS, ask) {
    const dev = FS.makedev(64, 8);
    FS.registerDevice(dev, {
      read(stream, buffer, offset, length) {
        if (stream.motuAnswered || length < 1) return 0;
        stream.motuAnswered = true;
        buffer[offset] = ask() ? 0x31 : 0x30;
        return 1;
      },
      write: () => 0,
    });
    if (!FS.analyzePath("/dev").exists) FS.mkdir("/dev");
    if (!FS.analyzePath("/dev/motu-gl").exists) FS.mkdev("/dev/motu-gl", dev);
  }

  // B G R A in memory -> R G B A, for ImageData.
  function toRgba(pixels) {
    const words = pixels.byteOffset % 4 === 0 ? new Uint32Array(pixels.buffer, pixels.byteOffset, pixels.length / 4)
      : new Uint32Array(pixels.slice().buffer);
    const out = new Uint8ClampedArray(words.length * 4), o32 = new Uint32Array(out.buffer);
    for (let i = 0; i < words.length; i++) {
      const v = words[i];
      o32[i] = (v & 0xff00ff00) | ((v >>> 16) & 0xff) | ((v & 0xff) << 16);
    }
    return out;
  }

  const api = { frameDevice, glDevice, toRgba };
  if (typeof module === "object" && module.exports) module.exports = api;
  else root.WjasmFrames = api;
})(typeof self !== "undefined" ? self : this);
