// What SFML does with EGL and OpenGL ES 2 on Android, small: a shared context on a 1x1 pbuffer, a second one that shares
// its textures on a window, sprites from client-side arrays, blending, scissor, a texture drawn into, read back.
// A second thread frees a texture through a context of its own that shares them, as a garbage collector does.
// Built as an arm64 library (translated, in a browser) and as a host program (-DHOST: the machine's own EGL).
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

static EGLDisplay dpy;
static EGLContext shared, context;
static EGLSurface small, window;
static GLuint program, sprite, target, fbo, shape, doomed;
static EGLConfig config;
static int W, H;

#define EGLS(X) X(eglGetDisplay) X(eglInitialize) X(eglChooseConfig) X(eglCreateContext) X(eglCreatePbufferSurface) X(eglCreateWindowSurface) \
  X(eglMakeCurrent) X(eglSwapBuffers) X(eglGetError) X(eglGetProcAddress) X(eglGetConfigAttrib) X(eglDestroySurface) X(eglDestroyContext)
#define GLS(X) X(glActiveTexture) X(glAttachShader) X(glBindAttribLocation) X(glBindFramebuffer) X(glBindTexture) X(glBlendFuncSeparate) \
  X(glCheckFramebufferStatus) X(glClear) X(glClearColor) X(glCompileShader) X(glCreateProgram) X(glCreateShader) X(glDisable) X(glDrawArrays) \
  X(glEnable) X(glEnableVertexAttribArray) X(glFramebufferTexture2D) X(glGenFramebuffers) X(glGenTextures) X(glGetError) X(glGetIntegerv) \
  X(glGetProgramInfoLog) X(glGetProgramiv) X(glGetShaderInfoLog) X(glGetShaderiv) X(glGetString) X(glGetUniformLocation) X(glLinkProgram) X(glReadPixels) \
  X(glScissor) X(glShaderSource) X(glTexImage2D) X(glTexParameteri) X(glTexSubImage2D) X(glUniform1i) X(glUniformMatrix4fv) X(glUseProgram) \
  X(glVertexAttribPointer) X(glViewport) X(glCopyTexSubImage2D) X(glDeleteTextures) X(glIsTexture) X(glFlush)
#define DECLARE(f) static __typeof__(&f) p_##f;
EGLS(DECLARE) GLS(DECLARE)

typedef struct { float x, y; unsigned char c[4]; float u, v; } Vertex;
static Vertex quad[6 * 2000];

static GLuint shader(GLenum kind, const char *text, char *log, int n) {
  const char *parts[2] = {"#version 100\n", text};
  GLuint s = p_glCreateShader(kind);
  GLint ok = 0;
  p_glShaderSource(s, 2, parts, NULL), p_glCompileShader(s), p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) p_glGetShaderInfoLog(s, n, NULL, log);
  return ok ? s : 0;
}
static GLuint texture(int w, int h, const void *data) {
  GLuint t;
  p_glGenTextures(1, &t), p_glBindTexture(GL_TEXTURE_2D, t);
  p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
  p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE), p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST), p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  return t;
}
static void add(Vertex *v, float x, float y, float w, float h, unsigned color) {
  static const float k[6][2] = {{0, 0}, {1, 0}, {0, 1}, {0, 1}, {1, 0}, {1, 1}};
  for (int i = 0; i < 6; i++) {
    v[i].x = x + w * k[i][0], v[i].y = y + h * k[i][1], v[i].u = k[i][0], v[i].v = k[i][1];
    memcpy(v[i].c, &color, 4);
  }
}
static void draw(GLuint tex, int w, int h, int sprites) {
  float m[16] = {2.f / w, 0, 0, 0, 0, -2.f / h, 0, 0, 0, 0, 1, 0, -1, 1, 0, 1};
  p_glUseProgram(program);
  p_glUniformMatrix4fv(p_glGetUniformLocation(program, "m"), 1, GL_FALSE, m);
  p_glUniform1i(p_glGetUniformLocation(program, "t"), 0);
  p_glActiveTexture(GL_TEXTURE0), p_glBindTexture(GL_TEXTURE_2D, tex);
  p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), &quad[0].x);
  p_glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), quad[0].c);
  p_glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), &quad[0].u);
  for (int i = 0; i < 3; i++) p_glEnableVertexAttribArray(i);
  p_glDrawArrays(GL_TRIANGLES, 0, 6 * sprites);
}

// Returns 0, or where it failed; what is not right goes to log.
int gl_start(EGLNativeWindowType native, int w, int h, char *log, int n) {
  W = w, H = h;
#ifdef HOST
  void *egl = dlopen("libEGL.so.1", RTLD_NOW);
#else
  void *egl = dlopen("libEGL.so", RTLD_NOW);
#endif
  if (!egl) return snprintf(log, n, "%s", dlerror()), 1;
#define FIND_EGL(f) if (!(p_##f = (__typeof__(p_##f)) dlsym(egl, #f))) return snprintf(log, n, "no " #f), 2;
  EGLS(FIND_EGL)
#define FIND_GL(f) if (!(p_##f = (__typeof__(p_##f)) p_eglGetProcAddress(#f))) return snprintf(log, n, "no " #f), 3;
  GLS(FIND_GL)
  EGLint major, minor, count = 0, tiny[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE}, two[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  EGLint want[] = {EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_SURFACE_TYPE,
#ifdef HOST
                   EGL_PBUFFER_BIT,
#else
                   EGL_PBUFFER_BIT | EGL_WINDOW_BIT,
#endif
                   EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
  dpy = p_eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!p_eglInitialize(dpy, &major, &minor)) return snprintf(log, n, "eglInitialize %x", p_eglGetError()), 4;
  if (!p_eglChooseConfig(dpy, want, &config, 1, &count) || !count) return snprintf(log, n, "no config"), 5;
  shared = p_eglCreateContext(dpy, config, EGL_NO_CONTEXT, two), small = p_eglCreatePbufferSurface(dpy, config, tiny);
  if (!p_eglMakeCurrent(dpy, small, small, shared)) return snprintf(log, n, "current %x", p_eglGetError()), 6;
  // In the shared context: the sprite's texture and the program.
  unsigned char px[16][16][4];
  for (int y = 0; y < 16; y++)
    for (int x = 0; x < 16; x++) px[y][x][0] = 16 * x, px[y][x][1] = 16 * y, px[y][x][2] = (x ^ y) & 1 ? 255 : 0, px[y][x][3] = x == y ? 0 : 200;
  sprite = texture(16, 16, px), doomed = texture(16, 16, px);
  GLuint v = shader(GL_VERTEX_SHADER, "attribute vec2 p; attribute vec4 c; attribute vec2 u; uniform mat4 m; varying vec4 vc; varying vec2 vu;"
                                      "void main() { gl_Position = m * vec4(p, 0.0, 1.0); vc = c; vu = u; }", log, n);
  GLuint f = shader(GL_FRAGMENT_SHADER, "precision mediump float; uniform sampler2D t; varying vec4 vc; varying vec2 vu;"
                                        "void main() { gl_FragColor = vc * texture2D(t, vu); }", log, n);
  if (!v || !f) return 7;
  program = p_glCreateProgram();
  p_glAttachShader(program, v), p_glAttachShader(program, f);
  p_glBindAttribLocation(program, 0, "p"), p_glBindAttribLocation(program, 1, "c"), p_glBindAttribLocation(program, 2, "u");
  p_glLinkProgram(program);
  GLint ok = 0;
  p_glGetProgramiv(program, GL_LINK_STATUS, &ok);
  if (!ok) return p_glGetProgramInfoLog(program, n, NULL, log), 8;
  p_glClearColor(1, 0, 1, 1);  // this context's own: the other must not see it
  p_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);

  context = p_eglCreateContext(dpy, config, shared, two);
#ifdef HOST
  EGLint size[] = {EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE};
  window = p_eglCreatePbufferSurface(dpy, config, size);
#else
  window = p_eglCreateWindowSurface(dpy, config, native, NULL);
#endif
  if (!p_eglMakeCurrent(dpy, window, window, context)) return snprintf(log, n, "window current %x", p_eglGetError()), 9;
  GLint box[4];
  float clear[4] = {};
  p_glGetIntegerv(GL_VIEWPORT, box);
  (void) clear;
  target = texture(64, 64, NULL), shape = texture(64, 64, NULL);
  p_glGenFramebuffers(1, &fbo), p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
  int status = p_glCheckFramebufferStatus(GL_FRAMEBUFFER);
  snprintf(log, n, "%s; viewport %d %d, framebuffer %x, error %x", (const char *) p_glGetString(GL_VERSION), box[2], box[3], status, p_glGetError());
  return 0;
}
// Another thread: a GL call with no context (ignored, as Android does), then the texture doomed freed in a context of its own.
static void *collector(void *arg) {
  int *bad = arg;
  EGLint tiny[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE}, two[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  p_glFlush();
  EGLContext c = p_eglCreateContext(dpy, config, shared, two);
  EGLSurface s = p_eglCreatePbufferSurface(dpy, config, tiny);
  if (!p_eglMakeCurrent(dpy, s, s, c)) *bad |= 0x100;
  if (!p_glGetString(GL_VERSION)) *bad |= 0x200;
  p_glDeleteTextures(1, &doomed), p_glFlush();
  if (p_glGetError()) *bad |= 0x400;
  p_eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  p_eglDestroySurface(dpy, s), p_eglDestroyContext(dpy, c);
  return NULL;
}
// One frame; its pixels (bottom up) to out if given.
int gl_frame(int k, int sprites, unsigned char *out) {
  p_glEnable(GL_BLEND);
  p_glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  p_glBindFramebuffer(GL_FRAMEBUFFER, fbo), p_glViewport(0, 0, 64, 64);  // sf::RenderTexture
  p_glClear(GL_COLOR_BUFFER_BIT);
  add(quad, 8, 8, 32, 32, 0xff80ffffu), add(quad + 6, 24, 24, 32, 32, 0x80ffff40u);
  draw(sprite, 64, 64, 2);
  p_glBindTexture(GL_TEXTURE_2D, shape), p_glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 64, 64);  // sf::Texture::update

  p_glBindFramebuffer(GL_FRAMEBUFFER, 0), p_glViewport(0, 0, W, H);
  p_glClear(GL_COLOR_BUFFER_BIT);
  for (int i = 0; i < sprites; i++) {
    int x = (i * 37 + k * 3) % W, y = (i * 53 + k) % H;
    add(quad + 6 * i, x, y, 16, 16, 0xff000000u | (unsigned) (i * 0x10503 + 0x404040));
  }
  draw(sprite, W, H, sprites);
  unsigned line[16];
  for (int i = 0; i < 16; i++) line[i] = 0xff0000ffu + (unsigned) (k << 8);
  p_glBindTexture(GL_TEXTURE_2D, shape), p_glTexSubImage2D(GL_TEXTURE_2D, 0, 4, 4, 16, 1, GL_RGBA, GL_UNSIGNED_BYTE, line);
  p_glEnable(GL_SCISSOR_TEST), p_glScissor(20, 20, 150, 100);
  add(quad, 10, H - 138, 128, 128, 0xffffffffu);
  draw(shape, W, H, 1);
  p_glDisable(GL_SCISSOR_TEST);
  if (k % 10 == 0) {  // the other context in between, as when SFML makes a texture
    p_eglMakeCurrent(dpy, small, small, shared), p_glClear(GL_COLOR_BUFFER_BIT), p_glDisable(GL_BLEND);
    p_eglMakeCurrent(dpy, window, window, context);
  }
  int bad = 0, collect = k == 1 && doomed;
  if (collect) {  // freed elsewhere while this thread draws; gone once this frame is shown (once)
    pthread_t t;
    if (!p_glIsTexture(doomed)) bad |= 0x800;
    pthread_create(&t, NULL, collector, &bad), pthread_join(t, NULL);
  }
  if (out) p_glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, out);
  p_eglSwapBuffers(dpy, window);
  if (collect && p_glIsTexture(doomed)) bad |= 0x1000;
  if (collect) doomed = 0;
  return (int) p_glGetError() | bad;
}

#ifndef HOST
// The same frame drawn from a coroutine, which is left and entered again before each: drawing must
// not care which stack it runs on.
void co_switch(void **save, void *const *load);
__asm__(".text\n.globl co_switch\n.type co_switch, %function\n.p2align 2\nco_switch:\n"
        "  sub sp, sp, #0x70\n  stp x19, x20, [sp]\n  stp x21, x22, [sp, #0x10]\n  stp x23, x24, [sp, #0x20]\n"
        "  stp x25, x26, [sp, #0x30]\n  stp x27, x28, [sp, #0x40]\n  stp x29, x30, [sp, #0x50]\n  str x30, [sp, #0x60]\n"
        "  mov x2, sp\n  str x2, [x0]\n  ldr x3, [x1]\n  mov sp, x3\n"
        "  ldp x19, x20, [sp]\n  ldp x21, x22, [sp, #0x10]\n  ldp x23, x24, [sp, #0x20]\n"
        "  ldp x25, x26, [sp, #0x30]\n  ldp x27, x28, [sp, #0x40]\n  ldp x29, x30, [sp, #0x50]\n  ldr x4, [sp, #0x60]\n"
        "  add sp, sp, #0x70\n  ret x4\n.size co_switch, .-co_switch\n");
static void *inside, *outside;
static int frame_k, frame_sprites, frame_result;
static unsigned char *frame_out;
static void drawer(void) {
  for (;;) {
    co_switch(&inside, &outside);
    frame_result = gl_frame(frame_k, frame_sprites, frame_out);
    co_switch(&inside, &outside);
  }
}
int gl_frame_inside(int k, int sprites, unsigned char *out) {
  static unsigned long long stack[16384] __attribute__((aligned(16)));
  if (!inside) stack[16384 - 2] = (unsigned long long) &drawer, inside = &stack[16384 - 14];
  frame_k = k, frame_sprites = sprites, frame_out = out, frame_result = -1;
  co_switch(&outside, &inside), co_switch(&outside, &inside);
  return frame_result;
}
#endif

#ifdef HOST
#include <stdlib.h>
int main(int argc, char **argv) {
  char log[1024] = "";
  int w = 640, h = 480, r = gl_start(0, w, h, log, sizeof log);
  fprintf(stderr, "start %d: %s\n", r, log);
  if (r) return 1;
  unsigned char *out = malloc(w * h * 4);
  for (int k = 0; k < 3; k++) r |= gl_frame(k, 300, k == 2 ? out : NULL);
  fwrite(out, 1, w * h * 4, stdout);
  return r;
}
#endif
