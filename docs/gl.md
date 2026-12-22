# The live view on the GPU

Status (2026-12-19): works in Chrome, on desktop and on Chrome for Android (Redmi Note 13 Pro), where
the live view goes from 8 to about 11 fps while swiping.

## What it does

The lagoon's live view (the app as a screen, `?screen=app`) is drawn by Skia's Ganesh GL backend on
WebGL2 instead of Skia's CPU raster. Evidence frames (captures, pictures a reply names) stay on the CPU
raster, unchanged: a GPU raster is not pixel-identical (text anti-aliasing: about 3% of a screen's pixels
differ, by at most 33 levels).

The pipeline is motu's `SkiaWebGLPipeline` (aosp/gl/, a copy of packages/android-browser/aosp-wasm/gl),
taken by the one renderer the page arms (`motu_webgl_arm`, asked by hwui's patched
`CanvasContext::create` through the weak `motu_live_pipeline`). What differs from motu's CheerpJ page:

- **Who owns the context.** hwui's RenderThread is a real pthread here, a worker with no DOM, in a frame
  the page does not show. The context is made on that thread, on an `OffscreenCanvas` of its own
  (`GL.createContext`). The build has no `OFFSCREENCANVAS_SUPPORT` and no `OFFSCREEN_FRAMEBUFFER`, so GL
  calls are not proxied: they run on the thread that made the context.
- **How a frame leaves.** After each whole frame, `transferToImageBitmap()` (the GPU's picture, no
  readback) is posted to the frame's main thread. motu's page plugin (wjasm/page/motu.js, on `snap/web/snap-web.js`) gives it to the page with the
  tick's answer (`frame: "gl"`, sent as `frame: "bitmap"`). One picture per answer, in order. An answer
  can come before its picture: hwui lets the JVM go on once the frame is synced and draws it afterwards.
  Such an answer waits for its picture, up to 2 s, then goes as `none` (the page keeps what it shows).
- **How the renderer knows.** `PageBridge.liveOnCanvas()` (robo/page-patches) reads one byte from
  `/dev/motu-gl` (motu's wjasm/page/frames-device.js). The page answers `1` only when it is a restored bridge page,
  not `?cpu`, and WebGL2 works on an OffscreenCanvas in a worker (probed at start). On `1` it arms the
  pipeline. The Node runner has no such device, so snapshots are taken on the CPU path and hold no GL
  state. The context is made at the first live frame after a restore.

## Without a context

If no WebGL2 context can be made on the render thread (the page's probe passed, the context did not), the
pipeline does not stop. It draws with Skia's CPU raster into its own surface and posts the pixels. The
frame's main thread turns them into bitmaps, in order, and the page gets the same answers. Forced with
`localStorage["wjasm-gl"] = "raster"` in the tree's origin (`motu_webgl_arm(2)`). Measured on the same
drags: 98 frames, median 21 ms (the CPU build: 93, 17 ms). Its screen is within 8 levels of the CPU
build's.

## Build

```
python3 aosp/build.py <aosp checkout> build/aosp-native-gl --gl && ninja -C build/aosp-native-gl   # Skia + Ganesh GL, -pthread (~4 min)
SNAP=1 AOSP_LIBS=$PWD/build/aosp-native AOSP_GL=$PWD/build/aosp-native-gl AOSP_GL_LDFLAGS=-sFULL_ES2=1 ./build.sh make static-jdk-image
JMODS_EXTRA=$PWD/build/desktop-jmod ./package.sh snap-gl java.desktop
PAGE_JAR=$PWD/build/robo-page-gl.jar robo/build-page.sh      # beside robo-page.jar: snapshots hold their jar open
PAGE_JAR=… PAGE=1 … robo/run-node.sh snapshot out/snap-gl robo/warm-lagoon.nrp <snap>
```

`AOSP_GL` swaps in the GL Skia, compiles the pipeline with hwui's own flags (read from
`build/aosp-native/build.ninja`), and links with `-sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2`.

## Measured (desktop, headless Chromium, SwiftShader, the same 4 drags)

| | CPU raster | GPU |
|---|---|---|
| answers with a picture | 93 | 146–154 |
| median answer | 17 ms | 10 ms |

## Measured (phone: Redmi Note 13 Pro, Chrome 159, real swipes, JVM in the top-app process)

Back to back, same conditions, 5 swipes of 1.5 s:

| | CPU raster | GPU |
|---|---|---|
| fps while swiping | 8.0 | 10.7–11.6 |
| frame interval (median) | 118 ms | 88–89 ms |
| answer (median) | 55 ms (Java 28, draw 26) | 35–38 ms (Java 19–21, draw 16) |
| picture on the page | 13 ms (bitmap from pixels) | 0 ms (the GPU's bitmap, moved) |

In GPU mode the page's `bitmaps` counter does not move (no pixels to make one from): wait for an answer
instead when measuring.

## Faster frames (2026-12-20, laptop: headless Chromium, SwiftShader, 6 drags of 1.5 s)

| | pictures/s | frame interval |
|---|---|---|
| GPU, as published 2026-12-19 | 30.7 | 32 ms |
| + move and tick sent together, no wait for the display when late | 40.7 | 24 ms |
| + picture apart from its answer (JVM thread and render thread at once) | (with the above) | |
| + picture shown as it is (`bitmaprenderer`, no copy on the page's thread) | 47 | 20.5 ms |
| + Skia without `-fexceptions` (but SkRawCodec) | 48 | 20 ms |
| + Ganesh out of Asyncify (`snap/asyncify-remove.txt`); quiet machine, interleaved with the above | 53.1 vs 52.1 | 19 ms |

- The page's renderer frame shares the page's process (and thread) since the throttle fix: what the page
  draws there, the JVM's proxied calls wait for. Without pictures at all a frame took 17-19 ms.
- Skia was all `-fexceptions` for SkRawCodec alone (Android.bp's FIXME): 142 -> 43 JS `invoke_*`
  imports, java.wasm 38.5 -> 36.7 MB, the render thread's work ~15% less. Same pixels.
- Asyncify narrowed: Skia's GPU code (`skgpu::*`, `Gr*`, `sktext::gpu::*`) is left out of it. Only the
  render thread runs it, and that thread now parks for a snapshot only while it waits for work
  (`snap_park_only_idle` / `snap_set_idle` in snap.c, called by hwui's RenderThread). build.sh passes
  the list only when libhwui has that guard. java.wasm 36.7 -> 35.7 MB, same 155 answers replayed, same
  pixels. On the laptop, frames are as fast as before (the render thread was ~4% busy). What it saves is
  a megabyte less for the phone to download and compile.
- A profile (build with `--profiling-funcs`) shows the JVM's main thread ~70% busy: the JIT's `jit_op`
  (one call per field access, invoke, new, checkcast) 14% alone, the interpreter ~12%. That is the next
  step (the JIT), not the drawing.
- A render thread never returns to its event loop, and Chromium has no `commit()`: it cannot show
  frames on a canvas of its own (transferControlToOffscreen). Hence the bitmap, shown without a copy.

## Open

- The native-libs runtime needs `-sFULL_ES2=1` in the same link (client-side vertex arrays):
  `AOSP_GL_LDFLAGS=-sFULL_ES2=1`. Checked (site out/snap-gl2): same pixels (0 differ), same answers
  (median 10 ms, 143–152 frames over the 4 drags), so it can stay in the shared link.
