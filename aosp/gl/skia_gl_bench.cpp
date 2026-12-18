// Step 1 of android-lagoon-webgl-surface.md: Skia's Ganesh GL backend on WebGL2, alone.
//
// Draws Android's own ripple shader (RippleShader.SHADER, read from the android-all jar the renderer
// runs: ripple_sksl.h) over a button-sized rect and over a screen-wide one, frame after frame with the
// progress moving — once through a WebGL2-backed SkSurface, once through a CPU raster SkSurface, the
// path every live frame takes today — and reports what each costs. GPU frames are timed to completion
// (a 1-pixel readback), not to submission, so a queued frame is not mistaken for a drawn one.
#include <emscripten.h>
#include <emscripten/html5.h>
#include <GLES3/gl3.h>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>
#include <cstdlib>

#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkPaint.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkRuntimeEffect.h"
#include "include/gpu/GrBackendSurface.h"
#include "include/gpu/GrDirectContext.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"
#include "include/gpu/ganesh/gl/GrGLBackendSurface.h"
#include "include/gpu/ganesh/gl/GrGLDirectContext.h"
#include "include/gpu/gl/GrGLInterface.h"
#include "include/gpu/ganesh/gl/GrGLMakeWebGLInterface.h"
#include "include/gpu/gl/GrGLTypes.h"
#include <algorithm>

#include "ripple_sksl.h"  // kRippleSkSL

static double now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

static sk_sp<SkShader> ripple(SkRuntimeEffect* effect, SkRect r, float progress) {
    SkRuntimeShaderBuilder b(sk_ref_sp(effect));
    const float cx = r.centerX(), cy = r.centerY();
    const float radius = std::max(r.width(), r.height()) * 0.6f;
    b.uniform("in_origin") = SkV2{cx, cy};
    b.uniform("in_touch") = SkV2{cx - r.width() * 0.2f, cy};
    b.uniform("in_progress") = progress;
    b.uniform("in_maxRadius") = radius;
    b.uniform("in_resolutionScale") = SkV2{1.f / r.width(), 1.f / r.height()};
    b.uniform("in_noiseScale") = SkV2{2.1f / r.width(), 2.1f / r.height()};
    b.uniform("in_hasMask") = 0.f;
    b.uniform("in_noisePhase") = progress * 0.4f;
    b.uniform("in_turbulencePhase") = progress * 3.f;
    b.uniform("in_tCircle1") = SkV2{0.3f, 0.5f};
    b.uniform("in_tCircle2") = SkV2{0.6f, 0.2f};
    b.uniform("in_tCircle3") = SkV2{0.1f, 0.8f};
    b.uniform("in_tRotation1") = SkV2{1.f, 0.f};
    b.uniform("in_tRotation2") = SkV2{0.f, 1.f};
    b.uniform("in_tRotation3") = SkV2{0.7f, 0.7f};
    b.uniform("in_color") = SkV4{0.4f, 0.31f, 0.64f, 0.24f};
    b.uniform("in_sparkleColor") = SkV4{1.f, 1.f, 1.f, 0.4f};
    b.child("in_shader") = SkShaders::Color(SK_ColorWHITE);
    return b.makeShader();
}

struct Result { double first, median, max; };

static Result run(SkSurface* surface, SkRuntimeEffect* effect, SkRect r, int frames, GrDirectContext* gpu) {
    double times[400];
    for (int i = 0; i < frames; i++) {
        const double t0 = now();
        SkCanvas* c = surface->getCanvas();
        c->clear(0xFFFAFAFA);
        SkPaint p;
        p.setShader(ripple(effect, r, (i % 60) / 60.f));
        c->drawRect(r, p);
        if (gpu) {
            gpu->flushAndSubmit(surface, GrSyncCpu::kNo);
            uint8_t px[4];
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);  // waits for the frame
        } else {
            SkPixmap pm;
            surface->peekPixels(&pm);
        }
        times[i] = now() - t0;
    }
    double sorted[400];
    std::copy(times + 1, times + frames, sorted);
    std::sort(sorted, sorted + frames - 1);
    return {times[0], sorted[(frames - 1) / 2], sorted[frames - 2]};
}

extern "C" EMSCRIPTEN_KEEPALIVE const char* motu_skia_gl_bench(int width, int height, int frames) {
    static std::string out;
    auto [effect, err] = SkRuntimeEffect::MakeForShader(SkString(kRippleSkSL));
    if (!effect) { out = std::string("{\"error\":\"ripple SkSL: ") + err.c_str() + "\"}"; return out.c_str(); }

    EmscriptenWebGLContextAttributes attrs;
    emscripten_webgl_init_context_attributes(&attrs);
    attrs.majorVersion = 2;
    attrs.alpha = false;
    attrs.antialias = false;
    attrs.stencil = true;
    attrs.preserveDrawingBuffer = true;
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx = emscripten_webgl_create_context("#surface", &attrs);
    if (ctx <= 0) { out = "{\"error\":\"no WebGL2 context\"}"; return out.c_str(); }
    emscripten_webgl_make_context_current(ctx);
    const char* renderer = (const char*)glGetString(GL_RENDERER);

    const double t0 = now();
    sk_sp<const GrGLInterface> gl = GrGLInterfaces::MakeWebGL();
    sk_sp<GrDirectContext> gpu = GrDirectContexts::MakeGL(gl);
    const double contextMs = now() - t0;
    if (!gpu) { out = "{\"error\":\"GrDirectContexts::MakeGL failed\"}"; return out.c_str(); }

    GrGLFramebufferInfo fb{0, GL_RGBA8};
    GrBackendRenderTarget target = GrBackendRenderTargets::MakeGL(width, height, 0, 8, fb);
    sk_sp<SkSurface> onGpu = SkSurfaces::WrapBackendRenderTarget(gpu.get(), target, kBottomLeft_GrSurfaceOrigin,
                                                                 kRGBA_8888_SkColorType, nullptr, nullptr);
    sk_sp<SkSurface> onCpu = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(width, height));
    if (!onGpu) { out = "{\"error\":\"WrapBackendRenderTarget failed\"}"; return out.c_str(); }

    const SkRect button = SkRect::MakeXYWH(150, 40, 172, 80);           // CounterControls' Add, device px
    const SkRect wide = SkRect::MakeXYWH(0, 0, width, height / 2);
    // The same frame on both: is the GPU drawing the ripple the CPU draws? Progress 0.35, mid-ripple.
    auto still = [&](SkSurface* sf) {
        sf->getCanvas()->clear(0xFFFAFAFA);
        SkPaint p;
        p.setShader(ripple(effect.get(), button, 0.35f));
        sf->getCanvas()->drawRect(button, p);
        if (sf == onGpu.get()) gpu->flushAndSubmit(sf, GrSyncCpu::kYes);
    };
    const SkImageInfo area = SkImageInfo::Make(172, 80, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    std::vector<uint32_t> a(172 * 80), c(172 * 80);
    still(onGpu.get());
    onGpu->readPixels(area, a.data(), 172 * 4, 150, 40);
    still(onCpu.get());
    onCpu->readPixels(area, c.data(), 172 * 4, 150, 40);
    int differ = 0, maxDelta = 0, painted = 0;
    for (size_t i = 0; i < a.size(); i++) {
        int d = 0;
        for (int k = 0; k < 32; k += 8) d = std::max(d, std::abs(int((a[i] >> k) & 255) - int((c[i] >> k) & 255)));
        if (d > 2) differ++;
        maxDelta = std::max(maxDelta, d);
        if (c[i] != 0xFFFAFAFA) painted++;
    }
    char buf[1400];
    Result gb = run(onGpu.get(), effect.get(), button, frames, gpu.get());
    Result gw = run(onGpu.get(), effect.get(), wide, frames, gpu.get());
    Result cb = run(onCpu.get(), effect.get(), button, frames, nullptr);
    Result cw = run(onCpu.get(), effect.get(), wide, std::min(frames, 20), nullptr);
    snprintf(buf, sizeof buf,
             "{\"renderer\":\"%s\",\"contextMs\":%.1f,"
             "\"gpuButton\":{\"first\":%.1f,\"median\":%.2f,\"max\":%.2f},"
             "\"gpuHalfScreen\":{\"first\":%.1f,\"median\":%.2f,\"max\":%.2f},"
             "\"cpuButton\":{\"first\":%.1f,\"median\":%.2f,\"max\":%.2f},"
             "\"cpuHalfScreen\":{\"first\":%.1f,\"median\":%.2f,\"max\":%.2f},"
             "\"sameFrame\":{\"pixels\":%d,\"paintedOnCpu\":%d,\"differBy3Plus\":%d,\"maxDelta\":%d}}",
             renderer ? renderer : "?", contextMs, gb.first, gb.median, gb.max, gw.first, gw.median, gw.max,
             cb.first, cb.median, cb.max, cw.first, cw.median, cw.max,
             (int)a.size(), painted, differ, maxDelta);
    still(onGpu.get());  // leave the mid-ripple frame on the canvas, to look at
    out = buf;
    return out.c_str();
}
