// For test/surface.sh: an arm64 library that draws on a SurfaceView from a thread of its own, as games and players do:
// by writing pixels (ANativeWindow_lock) or with OpenGL ES 2. Each frame: four quadrants, red, green / blue, white from the
// top left, and a black bar as wide as the window, 8 rows high, that goes down 8 rows a frame within the upper half.
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>

static ANativeWindow *window;
static pthread_t thread;
static atomic_int stop, frames;
static int use_gl, frame_ms;
static char problem[200];

static void pause_ms(int ms) {
  struct timespec t = {ms / 1000, ms % 1000 * 1000000L};
  nanosleep(&t, 0);
}
static int bar_at(int n, int h) { return n * 8 % (h / 2 - 8); }

static int draw_pixels(int n) {
  ANativeWindow_Buffer b;
  if (ANativeWindow_lock(window, &b, 0)) return snprintf(problem, sizeof problem, "lock failed");
  const int bar = bar_at(n, b.height);
  for (int y = 0; y < b.height; y++) {
    uint32_t *row = (uint32_t *) b.bits + (size_t) y * b.stride;
    for (int x = 0; x < b.width; x++)  // R first in memory
      row[x] = y >= bar && y < bar + 8 ? 0xff000000u : y < b.height / 2 ? (x < b.width / 2 ? 0xff0000ffu : 0xff00ff00u) : x < b.width / 2 ? 0xffff0000u : 0xffffffffu;
  }
  return ANativeWindow_unlockAndPost(window) ? snprintf(problem, sizeof problem, "post failed") : 0;
}

static EGLDisplay dpy;
static EGLSurface surface;
static EGLContext context;
static GLint place, color;
static GLuint shader(GLenum kind, const char *text) {
  GLuint s = glCreateShader(kind);
  GLint ok = 0;
  glShaderSource(s, 1, &text, 0), glCompileShader(s), glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) glGetShaderInfoLog(s, sizeof problem, 0, problem);
  return s;
}
static int start_gl(void) {
  const EGLint want[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_NONE};
  const EGLint es2[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  EGLConfig config;
  EGLint n = 0;
  dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!eglInitialize(dpy, 0, 0) || !eglChooseConfig(dpy, want, &config, 1, &n) || n < 1) return snprintf(problem, sizeof problem, "no config: %#x", eglGetError());
  surface = eglCreateWindowSurface(dpy, config, window, 0), context = eglCreateContext(dpy, config, 0, es2);
  if (!eglMakeCurrent(dpy, surface, surface, context)) return snprintf(problem, sizeof problem, "no context: %#x", eglGetError());
  GLuint p = glCreateProgram();
  glAttachShader(p, shader(GL_VERTEX_SHADER, "attribute vec2 at; uniform vec4 place; void main() { gl_Position = vec4(at * place.zw + place.xy, 0.0, 1.0); }"));
  glAttachShader(p, shader(GL_FRAGMENT_SHADER, "precision mediump float; uniform vec4 color; void main() { gl_FragColor = color; }"));
  glBindAttribLocation(p, 0, "at"), glLinkProgram(p), glUseProgram(p);
  place = glGetUniformLocation(p, "place"), color = glGetUniformLocation(p, "color");
  return problem[0];
}
static void quad(float x, float y, float w, float h, float r, float g, float b) {  // from memory, as many libraries do
  static const float corners[] = {0, 0, 1, 0, 0, 1, 1, 1};
  glUniform4f(place, x, y, w, h), glUniform4f(color, r, g, b, 1);
  glEnableVertexAttribArray(0), glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, corners), glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
static int draw_gl(int n) {
  EGLint w, h;
  eglQuerySurface(dpy, surface, EGL_WIDTH, &w), eglQuerySurface(dpy, surface, EGL_HEIGHT, &h);
  glViewport(0, 0, w, h), glClearColor(0.5, 0.5, 0.5, 1), glClear(GL_COLOR_BUFFER_BIT);
  quad(-1, 0, 1, 1, 1, 0, 0), quad(0, 0, 1, 1, 0, 1, 0), quad(-1, -1, 1, 1, 0, 0, 1), quad(0, -1, 1, 1, 1, 1, 1);
  quad(-1, 1 - 2.f * (bar_at(n, h) + 8) / h, 2, 16.f / h, 0, 0, 0);
  if (glGetError()) return snprintf(problem, sizeof problem, "a GL error");
  return eglSwapBuffers(dpy, surface) ? 0 : snprintf(problem, sizeof problem, "swap failed: %#x", eglGetError());
}

static void *run(void *arg) {
  if (!use_gl || !start_gl())
    while (!stop && !(use_gl ? draw_gl : draw_pixels)(frames)) frames++, pause_ms(frame_ms);
  if (use_gl) eglMakeCurrent(dpy, 0, 0, 0), eglDestroySurface(dpy, surface), eglDestroyContext(dpy, context);
  return 0;
}
JNIEXPORT void JNICALL Java_nativelib_SurfaceProbe_start(JNIEnv *env, jclass c, jobject s, jboolean gl, jint ms) {
  window = ANativeWindow_fromSurface(env, s), use_gl = gl, frame_ms = ms, stop = 0, frames = 0, problem[0] = 0;
  pthread_create(&thread, 0, run, 0);
}
JNIEXPORT void JNICALL Java_nativelib_SurfaceProbe_stop(JNIEnv *env, jclass c) {
  stop = 1, pthread_join(thread, 0), ANativeWindow_release(window);
}
JNIEXPORT jstring JNICALL Java_nativelib_SurfaceProbe_state(JNIEnv *env, jclass c) {
  char s[260];
  snprintf(s, sizeof s, "%d frames %s", (int) frames, problem);
  return (*env)->NewStringUTF(env, s);
}
