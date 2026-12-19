// hwui's frame, drawn by Skia's Ganesh GL backend on WebGL2 — step 2 of android-lagoon-webgl-surface.md.
//
// The host build of hwui draws with SkiaCpuPipeline into an ANativeWindow's buffer. This is the same
// pipeline shape (SkiaPipeline: recording, display lists, damage and layers stay hwui's own), with the
// frame rendered into a Ganesh surface over the page's `#gl` canvas instead. Only the LIVE surface gets
// it: the page arms `motu_webgl_arm()` just before the renderer for the live view is created, and
// CanvasContext::create (patched) asks `motu_live_pipeline` once. Every other renderer — evidence
// captures — stays on the CPU raster, so evidence frames are unchanged.
//
// The window is still the ImageReader's: only its size is read. Nothing is queued into it.
//
// WjASM: hwui's render thread is a pthread, a worker with no DOM, in a frame the page does not show. So
// the context is on an OffscreenCanvas that thread makes itself (WebGL calls are not proxied in this
// build: they run on the thread that owns the context), and each whole frame leaves as an ImageBitmap
// (transferToImageBitmap: the GPU's picture, no readback), posted to the frame's main thread, which
// hands it to the page with the tick's answer (snap/web/snap-web.js). Nothing of the context is in a
// snapshot: it is made at the first live frame after a restore (the page arms it only then).
#include <emscripten.h>
#include <emscripten/html5.h>
#include <GLES3/gl3.h>
#include <system/window.h>

#include "include/core/SkColorSpace.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"
#include "include/gpu/GrBackendSurface.h"
#include "include/gpu/GrDirectContext.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"
#include "include/gpu/ganesh/gl/GrGLBackendSurface.h"
#include "include/gpu/ganesh/gl/GrGLDirectContext.h"
#include "include/gpu/ganesh/gl/GrGLMakeWebGLInterface.h"
#include "include/gpu/gl/GrGLInterface.h"
#include "include/gpu/gl/GrGLTypes.h"

#include "DeviceInfo.h"
#include "LightingInfo.h"
#include "pipeline/skia/SkiaPipeline.h"
#include "renderthread/Frame.h"
#include "renderthread/RenderThread.h"

using namespace android::uirenderer::renderthread;

namespace android {
namespace uirenderer {
namespace skiapipeline {

namespace {
// One WebGL2 context on the page's canvas, and Skia's context over it, for the life of the page.
EMSCRIPTEN_WEBGL_CONTEXT_HANDLE gWebGL = 0;
sk_sp<GrDirectContext> gGr;

// A WebGL2 context on a new OffscreenCanvas of this thread: its handle, or 0.
EM_JS(int, motu_gl_create, (), {
    if (typeof OffscreenCanvas == 'undefined') return 0;
    return GL.createContext(new OffscreenCanvas(1, 1), {
        majorVersion: 2, minorVersion: 0, alpha: false, depth: false, stencil: true, antialias: false,
        premultipliedAlpha: true, preserveDrawingBuffer: false, powerPreference: 'high-performance',
        failIfMajorPerformanceCaveat: false, enableExtensionsByDefault: true,
    });
});
// The canvas at the window's size (resizing clears it: only when the size moved).
EM_JS(void, motu_gl_size, (int w, int h), {
    const c = GLctx.canvas;
    if (c.width != w || c.height != h) { c.width = w; c.height = h; }
});
// The frame just drawn, to the main thread: the canvas's buffer itself, moved (a new one replaces it).
EM_JS(void, motu_gl_present, (), {
    const c = GLctx.canvas, bitmap = c.transferToImageBitmap();
    postMessage({ motuGLFrame: bitmap, width: c.width, height: c.height }, [bitmap]);
});

// A frame drawn without the GPU (no context could be made: see useGpu), to the main thread as pixels,
// RGBA premultiplied (the window is opaque); the frame's main thread makes them a bitmap.
EM_JS(void, motu_gl_present_pixels, (const void* ptr, int w, int h, int rowBytes), {
    const n = h * rowBytes, copy = new Uint8ClampedArray(n);
    copy.set(HEAPU8.subarray(ptr, ptr + n));
    postMessage({ motuGLPixels: copy.buffer, width: w, height: h, rowBytes: rowBytes }, [copy.buffer]);
});

bool gForceRaster = false;  // the page asked for the fallback (motu_webgl_arm(2)): to test it
int gGpu = -1;              // decided once: 1 on the GPU, 0 drawn by Skia's CPU raster in this pipeline

GrDirectContext* webgl();

// Whether frames are drawn on the GPU. When no WebGL2 context can be made on this thread (the page's
// probe passed, the context did not), the pipeline still answers: it draws with Skia's CPU raster and
// sends the pixels the same way, so the page never waits for frames that cannot come.
bool useGpu() {
    if (gGpu < 0) {
        gGpu = !gForceRaster && webgl() != nullptr;
        if (!gGpu) ALOGE("motu webgl: drawing the live view without the GPU");
    }
    return gGpu == 1;
}

GrDirectContext* webgl() {
    if (gGr) {
        emscripten_webgl_make_context_current(gWebGL);
        return gGr.get();
    }
    EmscriptenWebGLContextAttributes attrs;
    emscripten_webgl_init_context_attributes(&attrs);
    attrs.majorVersion = 2;
    attrs.alpha = false;       // the window is opaque
    attrs.antialias = false;   // Skia anti-aliases itself, as on the device
    attrs.stencil = true;      // Ganesh clips with the stencil
    attrs.depth = false;
    attrs.preserveDrawingBuffer = false;  // each frame is moved out whole; a skipped one sends nothing
    (void)attrs;  // motu_gl_create's own (the same choices)
    gWebGL = motu_gl_create();
    if (gWebGL <= 0) {
        ALOGE("motu webgl: no WebGL2 context on an OffscreenCanvas (%d)", (int)gWebGL);
        return nullptr;
    }
    emscripten_webgl_make_context_current(gWebGL);
    gGr = GrDirectContexts::MakeGL(GrGLInterfaces::MakeWebGL());
    if (!gGr) ALOGE("motu webgl: GrDirectContexts::MakeGL failed");
    return gGr.get();
}
}  // namespace

class SkiaWebGLPipeline : public SkiaPipeline {
public:
    SkiaWebGLPipeline(RenderThread& thread) : SkiaPipeline(thread) {}

    bool pinImages(std::vector<SkImage*>&) override { return false; }
    bool pinImages(LsaVector<sk_sp<Bitmap>>&) override { return false; }
    void unpinImages() override {}

    void renderLayersImpl(const LayerUpdateQueue& layers, bool opaque) override {
        for (size_t i = 0; i < layers.entries().size(); i++) {
            RenderNode* layerNode = layers.entries()[i].renderNode.get();
            if (CC_UNLIKELY(layerNode->getLayerSurface() == nullptr)) continue;
            if (!renderLayerImpl(layerNode, layers.entries()[i].damage)) return;
        }
    }

    // A layer is a texture on the same context: an offscreen render target, as on the device.
    bool createOrUpdateLayer(RenderNode* node, const DamageAccumulator& damageAccumulator,
                             ErrorHandler* errorHandler) override {
        const int w = ceilf(node->getWidth() / float(LAYER_SIZE)) * LAYER_SIZE;
        const int h = ceilf(node->getHeight() / float(LAYER_SIZE)) * LAYER_SIZE;
        SkSurface* layer = node->getLayerSurface();
        if (layer && layer->width() == w && layer->height() == h) return false;
        SkImageInfo info = SkImageInfo::Make(w, h, getSurfaceColorType(), kPremul_SkAlphaType,
                                             getSurfaceColorSpace());
        SkSurfaceProps props(0, kUnknown_SkPixelGeometry);
        GrDirectContext* gr = useGpu() ? webgl() : nullptr;
        node->setLayerSurface(gr ? SkSurfaces::RenderTarget(gr, skgpu::Budgeted::kYes, info, 0,
                                                            kTopLeft_GrSurfaceOrigin, &props)
                                 : SkSurfaces::Raster(info, &props));
        if (node->getLayerSurface()) {
            Matrix4 windowTransform;
            damageAccumulator.computeCurrentTransform(&windowTransform);
            node->getSkiaLayer()->inverseTransformInWindow.loadInverse(windowTransform);
        } else if (errorHandler) {
            errorHandler->onError(std::string("motu webgl: unable to create a layer for ") + node->getName());
        }
        return true;
    }

    void setHardwareBuffer(AHardwareBuffer*) override {}
    bool hasHardwareBuffer() override { return false; }

    MakeCurrentResult makeCurrent() override {
        if (!useGpu()) return MakeCurrentResult::AlreadyCurrent;
        return webgl() ? MakeCurrentResult::AlreadyCurrent : MakeCurrentResult::Failed;
    }
    Frame getFrame() override { return Frame(mWidth, mHeight, 0); }

    DrawResult draw(const Frame& frame, const SkRect& screenDirty, const SkRect& dirty,
                    const LightGeometry& lightGeometry, LayerUpdateQueue* layerUpdateQueue,
                    const Rect& contentDrawBounds, bool opaque, const LightInfo& lightInfo,
                    const std::vector<sp<RenderNode>>& renderNodes, FrameInfoVisualizer* profiler,
                    const HardwareBufferRenderParams& bufferParams, std::mutex& profilerLock) override {
        if (!mSurface) return {false, DrawResult::kUnknownTime, android::base::unique_fd{}};
        LightingInfo::updateLighting(lightGeometry, lightInfo);
        renderFrame(*layerUpdateQueue, dirty, renderNodes, opaque, contentDrawBounds, mSurface,
                    SkMatrix::I());
        if (!useGpu()) {
            SkPixmap pm;
            if (mSurface->peekPixels(&pm)) motu_gl_present_pixels(pm.addr(), pm.width(), pm.height(), (int)pm.rowBytes());
            return {true, DrawResult::kUnknownTime, android::base::unique_fd{}};
        }
        gGr->flushAndSubmit(mSurface.get(), GrSyncCpu::kNo);
        // A whole frame is on the canvas: it goes to the page now.
        motu_gl_present();
        return {true, DrawResult::kUnknownTime, android::base::unique_fd{}};
    }

    bool swapBuffers(const Frame&, DrawResult&, const SkRect&, FrameInfo*, bool* requireSwap) override {
        *requireSwap = false;  // the browser presents the canvas
        return false;
    }
    DeferredLayerUpdater* createTextureLayer() override { return nullptr; }

    // Only the window's SIZE: the canvas is sized to it and the default framebuffer wrapped.
    bool setSurface(ANativeWindow* window, SwapBehavior) override {
        mSurface.reset();
        if (!window) return true;
        window->query(window, NATIVE_WINDOW_WIDTH, &mWidth);
        window->query(window, NATIVE_WINDOW_HEIGHT, &mHeight);
        if (!useGpu()) {
            mSurface = SkSurfaces::Raster(SkImageInfo::Make(mWidth, mHeight, kRGBA_8888_SkColorType,
                                                            kPremul_SkAlphaType, mSurfaceColorSpace));
            return mSurface != nullptr;
        }
        GrDirectContext* gr = webgl();
        if (!gr) return false;
        // Resizing a canvas clears it, and the browser may composite that cleared canvas before the
        // next draw: a black frame. So resize only when the size moved.
        motu_gl_size(mWidth, mHeight);
        GrGLFramebufferInfo fb{0, GL_RGBA8};
        GrBackendRenderTarget target = GrBackendRenderTargets::MakeGL(mWidth, mHeight, 0, 8, fb);
        mSurface = SkSurfaces::WrapBackendRenderTarget(gr, target, kBottomLeft_GrSurfaceOrigin,
                                                       kRGBA_8888_SkColorType, mSurfaceColorSpace, nullptr);
        if (!mSurface) ALOGE("motu webgl: cannot wrap the canvas (%dx%d)", mWidth, mHeight);
        return mSurface != nullptr;
    }
    [[nodiscard]] android::base::unique_fd flush() override { return android::base::unique_fd(-1); }
    void onStop() override {}
    bool isSurfaceReady() override { return mSurface != nullptr; }
    bool isContextReady() override { return gGr != nullptr || gGpu == 0; }
    const SkM44& getPixelSnapMatrix() const override {
        static const SkM44 sSnap = SkM44();
        return sSnap;
    }

private:
    sk_sp<SkSurface> mSurface;
    int mWidth = 0, mHeight = 0;
};

}  // namespace skiapipeline
}  // namespace uirenderer
}  // namespace android

namespace {
bool gArmed = false;
}

// The page arms it just before the live view's renderer is created; the next CanvasContext takes it.
// 2: armed, and drawn without the GPU (the fallback, to test it).
extern "C" EMSCRIPTEN_KEEPALIVE void motu_webgl_arm(int on) {
    gArmed = on != 0;
    if (on == 2) android::uirenderer::skiapipeline::gForceRaster = true;
}

// Asked by CanvasContext::create (patched): the WebGL pipeline for the armed renderer, else null (CPU).
extern "C" android::uirenderer::renderthread::IRenderPipeline* motu_live_pipeline(
        android::uirenderer::renderthread::RenderThread& thread) {
    if (!gArmed) return nullptr;
    gArmed = false;
    return new android::uirenderer::skiapipeline::SkiaWebGLPipeline(thread);
}
