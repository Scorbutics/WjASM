// Runs the translated glprobe in a browser, on a worker thread: its third frame, drawn in a coroutine, goes to the server (frame.rgba), then
// frames are timed. Built and served by test/gl/run.sh.
#include <emscripten.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "ecv.h"

extern "C" {
ECV_DESC(glprobe);
extern void (*ecv_window_size)(uint64_t window, int *w, int *h);
extern void (*ecv_window_post)(uint64_t window, int w, int h, const void *rgba);
}
static const int W = 640, H = 480;
static ecv_lib *lib;
static int posted;
EM_JS(void, probe_post, (const char *name, const void *p, int n), {
  var x = new XMLHttpRequest();
  x.open("POST", "/" + UTF8ToString(name), false);
  x.send(HEAPU8.slice(p, p + n));
});
EM_JS(void, renderer, (char *out, int n), {  // who really draws: a GPU, or Chrome's software renderer
  var g = GL.currentContext.GLctx, x = g.getExtension("WEBGL_debug_renderer_info");
  stringToUTF8(x ? g.getParameter(x.UNMASKED_RENDERER_WEBGL) : "unknown", out, n);
});
static void say(const char *s) { printf("%s\n", s), probe_post("log", s, (int) strlen(s)); }
static uint64_t call(const char *f, std::initializer_list<uint64_t> a) { return ecv_call(lib, ecv_sym(lib, f), a.begin(), (int) a.size(), nullptr, 0, nullptr); }

static void *test(void *) {
  static char log[1024], t[256];
  ecv_window_size = [](uint64_t, int *w, int *h) { *w = W, *h = H; };
  ecv_window_post = [](uint64_t, int, int, const void *) { posted++; };
  lib = ecv_load(&glprobe_desc);
  int r = (int) call("gl_start", {7, W, H, (uint64_t) (uintptr_t) log, sizeof log});
  snprintf(t, sizeof t, "start %d: %s", r, log), say(t);
  if (!r) renderer(t, sizeof t), say(t);
  std::vector<uint8_t> out(W * H * 4);
  for (uint64_t k = 0; !r && k < 3; k++) r |= (int) call(k ? "gl_frame_inside" : "gl_frame", {k, 300, k == 2 ? (uint64_t) (uintptr_t) out.data() : 0});
  probe_post("frame.rgba", out.data(), (int) out.size());
  snprintf(t, sizeof t, "3 frames: error %d, posted %d", r, posted), say(t);
  for (uint64_t sprites : {300, 2000}) {
    double t0 = emscripten_get_now(), n = 200;
    for (uint64_t k = 0; !r && k < n; k++) r |= (int) call("gl_frame", {k, sprites, 0});
    snprintf(t, sizeof t, "%d sprites: %.2f ms per frame", (int) sprites, (emscripten_get_now() - t0) / n), say(t);
  }
  say(r ? "FAILED" : "done");
  return nullptr;
}
int main() {
  pthread_t t;
  ecv_thread_create(&t, nullptr, test, nullptr);
  pthread_join(t, nullptr);
  return 0;
}
