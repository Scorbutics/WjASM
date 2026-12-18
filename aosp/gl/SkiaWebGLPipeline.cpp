// hwui's frame, drawn by Skia's Ganesh GL backend on WebGL2 — step 2 of android-lagoon-webgl-surface.md.
//
// The host build of hwui draws with SkiaCpuPipeline into an ANativeWindow's buffer. This is the same
// pipeline shape (SkiaPipeline: recording, display lists, damage and layers stay hwui's own), with the
// frame rendered into a Ganesh surface over the page's `#gl` canvas instead. Only the LIVE surface gets
// it: the page arms `motu_webgl_arm()` just before the renderer for the live view is created, and
// CanvasContext::create (patched) asks `motu_live_pipeline` once. Every other renderer — evidence
// captures — stays on the CPU raster, so evidence frames are unchanged.
//
// The window is still the ImageReader's: only its size is read. Nothing is queued into it; the picture
// is on the canvas, which the browser composites when the frame's JS task ends.
#include <emscripten.h>
#include <emscripten/html5.h>
#include <GLES3/gl3.h>
#include <system/window.h>

#include "include/core/SkColorSpace.h"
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
    attrs.preserveDrawingBuffer = true;  // a skipped frame keeps showing the last one
    gWebGL = emscripten_webgl_create_context("#gl", &attrs);
    if (gWebGL <= 0) {
        ALOGE("motu webgl: no WebGL2 context on #gl (%d)", (int)gWebGL);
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
        GrDirectContext* gr = webgl();
        node->setLayerSurface(gr ? SkSurfaces::RenderTarget(gr, skgpu::Budgeted::kYes, info, 0,
                                                            kTopLeft_GrSurfaceOrigin, &props)
                                 : nullptr);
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
        gGr->flushAndSubmit(mSurface.get(), GrSyncCpu::kNo);
        // A whole frame is on the canvas: the page may show it (an empty canvas over the CPU frame
        // would be a black flash while the first GL frame is still being made).
        EM_ASM({ globalThis.motuGLFrame?.(); });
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
        GrDirectContext* gr = webgl();
        if (!gr) return false;
        // Resizing a canvas clears it, and the browser may composite that cleared canvas before the
        // next draw: a black frame. So resize only when the size moved.
        int cw = 0, ch = 0;
        emscripten_get_canvas_element_size("#gl", &cw, &ch);
        if (cw != mWidth || ch != mHeight) emscripten_set_canvas_element_size("#gl", mWidth, mHeight);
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
    bool isContextReady() override { return gGr != nullptr; }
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
extern "C" EMSCRIPTEN_KEEPALIVE void motu_webgl_arm(int on) { gArmed = on != 0; }

// Asked by CanvasContext::create (patched): the WebGL pipeline for the armed renderer, else null (CPU).
extern "C" android::uirenderer::renderthread::IRenderPipeline* motu_live_pipeline(
        android::uirenderer::renderthread::RenderThread& thread) {
    if (!gArmed) return nullptr;
    gArmed = false;
    return new android::uirenderer::skiapipeline::SkiaWebGLPipeline(thread);
}
