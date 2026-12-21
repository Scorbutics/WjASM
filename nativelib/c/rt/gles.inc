// EGL and OpenGL ES 2 for the guest, over WebGL 2 (Emscripten's GL library). A first version: what SFML uses.
//
// WebGL has no shared contexts and a context belongs to one thread. So contexts that share are one WebGL context, on
// a canvas of its own in the thread that first uses it; what differs between them (bindings, blending, the viewport) is
// saved and put back when another becomes current. A surface, a window's too, is a framebuffer object: framebuffer 0 of
// the guest is the current surface's. eglSwapBuffers reads the window's frame back and gives it to ecv_window_post.
//
// Another thread may still make a context of that group current: what a program does there is free what it no longer
// uses, as a garbage collector or a resource's destructor does on whatever thread it runs. Its deletions wait in the group
// and are made by the owning thread at its next eglMakeCurrent or eglSwapBuffers, so the names stay taken until then. It
// is answered glGetError, glFlush, glFinish and glGetString; any other call stops the program with a message naming it.
// A GL call with no context current is ignored, as Android ignores it.
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <emscripten.h>

extern "C" {
void (*ecv_window_size)(uint64_t window, int *w, int *h);
void (*ecv_window_post)(uint64_t window, int w, int h, const void *rgba);  // rows from the bottom up
}

EM_JS_DEPS(ecv_gles, "$GL");
EM_JS(int, ecv_webgl_new, (), {
  var c = new OffscreenCanvas(1, 1);
  return GL.createContext(c, {majorVersion : 2, minorVersion : 0, alpha : true, depth : false, stencil : false, antialias : false, premultipliedAlpha : true, preserveDrawingBuffer : true});
});
EM_JS(int, ecv_webgl_use, (int h), { return GL.makeContextCurrent(h) ? 1 : 0; });

enum GlKind { GL_KIND_TEXTURE, GL_KIND_BUFFER, GL_KIND_FRAMEBUFFER, GL_KIND_RENDERBUFFER, GL_KIND_PROGRAM, GL_KIND_SHADER };
struct GlGroup {
  int webgl = 0, contexts = 0;
  pthread_t owner;
  std::string vendor, renderer, extensions;  // for another thread's glGetString
  std::mutex lock;
  std::vector<std::pair<GlKind, GLuint>> doomed;  // freed on another thread, for the owner to delete
  std::atomic<bool> pending{false};
};
struct GlSurface {
  int w, h;
  uint64_t window;  // 0: a pbuffer
  GLuint fbo = 0, color = 0, depth = 0;
  GlGroup *group = nullptr;  // whose WebGL context holds its framebuffer
  std::vector<uint8_t> pixels;
};
struct GlContext {
  GlGroup *group;
  bool used = false;
  GLint program = 0, array = 0, element = 0, unit = GL_TEXTURE0, texture[8] = {}, fbo = 0, view[4] = {}, box[4] = {}, renderbuffer = 0;
  GLint src = GL_ONE, dst = GL_ZERO, srca = GL_ONE, dsta = GL_ZERO, eq = GL_FUNC_ADD, eqa = GL_FUNC_ADD;
  GLfloat clear[4] = {};
  GLboolean on[5] = {}, mask[4] = {1, 1, 1, 1};
  GLuint vao = 0;
};
static const GLenum GL_SWITCHES[5] = {GL_BLEND, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_CULL_FACE, GL_STENCIL_TEST};
static thread_local GlContext *gl_now;
static thread_local GlSurface *gl_surface;
static thread_local bool gl_foreign;  // gl_now's WebGL context is another thread's
static bool gl_here() { return gl_now && !gl_foreign; }

static void gl_delete_now(GlKind kind, GLuint id) {
  switch (kind) {
    case GL_KIND_TEXTURE: return glDeleteTextures(1, &id);
    case GL_KIND_BUFFER: return glDeleteBuffers(1, &id);
    case GL_KIND_FRAMEBUFFER: return glDeleteFramebuffers(1, &id);
    case GL_KIND_RENDERBUFFER: return glDeleteRenderbuffers(1, &id);
    case GL_KIND_PROGRAM: return glDeleteProgram(id);
    case GL_KIND_SHADER: return glDeleteShader(id);
  }
}
static void gl_drain(GlGroup *g) {  // on the owner, its context current: what other threads freed
  if (!g->pending.load(std::memory_order_acquire)) return;
  std::vector<std::pair<GlKind, GLuint>> all;
  {
    std::lock_guard<std::mutex> l(g->lock);
    all.swap(g->doomed), g->pending = false;
  }
  for (auto [kind, id] : all) gl_delete_now(kind, id);
}
static void gl_delete(GlKind kind, GLsizei n, const GLuint *ids) {
  if (gl_here()) {
    gl_drain(gl_now->group);
    for (GLsizei i = 0; i < n; i++) gl_delete_now(kind, ids[i]);
  } else if (gl_now) {
    GlGroup *g = gl_now->group;
    std::lock_guard<std::mutex> l(g->lock);
    for (GLsizei i = 0; i < n; i++)
      if (ids[i]) g->doomed.push_back({kind, ids[i]});
    g->pending = true;
  }
}
// A call that only the owning thread's WebGL context answers, made elsewhere.
static void gl_elsewhere(State *st, const char *name) {
  if (gl_now) die("egl: %s on a thread whose context shares a WebGL context that another thread owns: a WebGL context belongs to one thread, "
                  "and here only deletions, glGetError, glFlush, glFinish and glGetString are answered", name);
  static std::atomic<int> said{0};
  if (said++ < 5) say("egl: %s with no current context: ignored, as on Android", name);
  st->gpr.x0.qword = 0;
}
static thread_local EGLint egl_error = EGL_SUCCESS;
static EGLBoolean egl_fail(EGLint e) { return egl_error = e, EGL_FALSE; }

static void gl_save(GlContext &c) {
  glGetIntegerv(GL_CURRENT_PROGRAM, &c.program), glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &c.array);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &c.unit), glGetIntegerv(GL_FRAMEBUFFER_BINDING, &c.fbo), glGetIntegerv(GL_RENDERBUFFER_BINDING, &c.renderbuffer);
  if (gl_surface && c.fbo == (GLint) gl_surface->fbo) c.fbo = 0;
  for (int i = 0; i < 8; i++) glActiveTexture(GL_TEXTURE0 + i), glGetIntegerv(GL_TEXTURE_BINDING_2D, &c.texture[i]);
  glGetIntegerv(GL_VIEWPORT, c.view), glGetIntegerv(GL_SCISSOR_BOX, c.box), glGetFloatv(GL_COLOR_CLEAR_VALUE, c.clear);
  glGetIntegerv(GL_BLEND_SRC_RGB, &c.src), glGetIntegerv(GL_BLEND_DST_RGB, &c.dst), glGetIntegerv(GL_BLEND_SRC_ALPHA, &c.srca);
  glGetIntegerv(GL_BLEND_DST_ALPHA, &c.dsta), glGetIntegerv(GL_BLEND_EQUATION_RGB, &c.eq), glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &c.eqa);
  glGetBooleanv(GL_COLOR_WRITEMASK, c.mask);
  for (int i = 0; i < 5; i++) c.on[i] = glIsEnabled(GL_SWITCHES[i]);
}
static void gl_restore(GlContext &c) {
  if (!c.used) {
    c.used = true;
    glGenVertexArrays(1, &c.vao);
    c.view[2] = c.box[2] = gl_surface->w, c.view[3] = c.box[3] = gl_surface->h;
  }
  glBindVertexArray(c.vao);  // its vertex arrays and element buffer
  glUseProgram(c.program), glBindBuffer(GL_ARRAY_BUFFER, c.array);
  for (int i = 0; i < 8; i++) glActiveTexture(GL_TEXTURE0 + i), glBindTexture(GL_TEXTURE_2D, c.texture[i]);
  glActiveTexture(c.unit), glBindRenderbuffer(GL_RENDERBUFFER, c.renderbuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, c.fbo ? c.fbo : gl_surface->fbo);
  glViewport(c.view[0], c.view[1], c.view[2], c.view[3]), glScissor(c.box[0], c.box[1], c.box[2], c.box[3]);
  glClearColor(c.clear[0], c.clear[1], c.clear[2], c.clear[3]);
  glBlendFuncSeparate(c.src, c.dst, c.srca, c.dsta), glBlendEquationSeparate(c.eq, c.eqa);
  glColorMask(c.mask[0], c.mask[1], c.mask[2], c.mask[3]);
  for (int i = 0; i < 5; i++) (c.on[i] ? glEnable : glDisable)(GL_SWITCHES[i]);
}
static void gl_make(GlSurface &s) {  // its framebuffer; the bindings are the caller's to put back
  glGenFramebuffers(1, &s.fbo), glGenRenderbuffers(1, &s.color), glGenRenderbuffers(1, &s.depth);
  glBindFramebuffer(GL_FRAMEBUFFER, s.fbo);
  glBindRenderbuffer(GL_RENDERBUFFER, s.color), glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, s.w, s.h);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, s.color);
  glBindRenderbuffer(GL_RENDERBUFFER, s.depth), glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, s.w, s.h);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, s.depth);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) die("egl: no framebuffer of %d x %d", s.w, s.h);
}
static EGLBoolean g_make_current(uint64_t, GlSurface *draw, GlSurface *read, GlContext *c) {
  if (draw != read || !c != !draw) return egl_fail(EGL_BAD_MATCH);
  if (c == gl_now && draw == gl_surface) return EGL_TRUE;
  if (gl_here()) gl_save(*gl_now);
  gl_now = c, gl_surface = draw, gl_foreign = false;
  if (!c) return EGL_TRUE;
  GlGroup *g = c->group;
  if (g->webgl && !pthread_equal(g->owner, pthread_self())) return gl_foreign = true, EGL_TRUE;  // see the top
  if (!g->webgl) {
    g->webgl = ecv_webgl_new(), g->owner = pthread_self();
    if (!g->webgl) return gl_now = nullptr, gl_surface = nullptr, egl_fail(EGL_BAD_ALLOC);
    if (!ecv_webgl_use(g->webgl)) return egl_fail(EGL_BAD_CONTEXT);
    for (auto [what, to] : {std::pair{GL_VENDOR, &g->vendor}, {GL_RENDERER, &g->renderer}, {GL_EXTENSIONS, &g->extensions}})
      if (auto *t = (const char *) glGetString(what)) *to = t;
  }
  if (!ecv_webgl_use(g->webgl)) return egl_fail(EGL_BAD_CONTEXT);
  if (!draw->fbo) gl_make(*draw), draw->group = g;
  gl_restore(*c);
  gl_drain(g);
  return EGL_TRUE;
}
static EGLint egl_attrib(EGLint name) {
  switch (name) {
    case EGL_RED_SIZE: case EGL_GREEN_SIZE: case EGL_BLUE_SIZE: case EGL_ALPHA_SIZE: case EGL_STENCIL_SIZE: return 8;
    case EGL_BUFFER_SIZE: return 32;
    case EGL_DEPTH_SIZE: return 24;
    case EGL_CONFIG_ID: case EGL_NATIVE_VISUAL_ID: return 1;  // WINDOW_FORMAT_RGBA_8888
    case EGL_SURFACE_TYPE: return EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
    case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT: return EGL_OPENGL_ES2_BIT;
    case EGL_MAX_PBUFFER_WIDTH: case EGL_MAX_PBUFFER_HEIGHT: return 4096;
    case EGL_CONFIG_CAVEAT: return EGL_NONE;
    case EGL_COLOR_BUFFER_TYPE: return EGL_RGB_BUFFER;
    default: return 0;
  }
}
static EGLBoolean g_choose_config(uint64_t, const EGLint *want, uint64_t *out, EGLint n, EGLint *count) {
  bool ok = true;
  for (; want && *want != EGL_NONE; want += 2) {
    EGLint have = egl_attrib(want[0]);
    if (want[1] == EGL_DONT_CARE) continue;
    if (want[0] == EGL_SURFACE_TYPE || want[0] == EGL_RENDERABLE_TYPE || want[0] == EGL_CONFORMANT) ok &= (have & want[1]) == want[1];
    else if (want[0] == EGL_CONFIG_CAVEAT || want[0] == EGL_CONFIG_ID || want[0] == EGL_COLOR_BUFFER_TYPE) ok &= have == want[1];
    else ok &= have >= want[1];  // the sizes
  }
  *count = ok;
  if (ok && out && n > 0) *out = 1;
  return EGL_TRUE;
}
static EGLBoolean g_swap(uint64_t, GlSurface *s) {
  if (!gl_now || s != gl_surface) return egl_fail(EGL_BAD_SURFACE);
  if (!s->window) return EGL_TRUE;
  if (gl_foreign) die("egl: eglSwapBuffers of a window on a thread whose context shares a WebGL context that another thread owns");
  gl_drain(gl_now->group);
  GLint fbo, pack;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo), glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
  s->pixels.resize((size_t) s->w * s->h * 4);
  double t0 = emscripten_get_now();
  glBindFramebuffer(GL_FRAMEBUFFER, s->fbo), glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glReadPixels(0, 0, s->w, s->h, GL_RGBA, GL_UNSIGNED_BYTE, s->pixels.data());
  glBindFramebuffer(GL_FRAMEBUFFER, fbo), glPixelStorei(GL_PACK_ALIGNMENT, pack);
  double t1 = emscripten_get_now();
  if (ecv_window_post) ecv_window_post(s->window, s->w, s->h, s->pixels.data());
  // What a window's frame costs here, now and then: the reading back, and the handing over.
  static thread_local double read, post, from;
  static thread_local int frames;
  read += t1 - t0, post += emscripten_get_now() - t1;
  if (!frames++) from = t0;
  if (frames == 1800) {
    say("egl: %d frames of %d x %d in %.0f ms: %.2f ms a frame read back, %.2f handed to the window", frames, s->w, s->h,
        emscripten_get_now() - from, read / frames, post / frames);
    read = post = frames = 0;
  }
  return EGL_TRUE;
}
static void g_shader_source(GLuint shader, GLsizei n, const uint64_t *text, const GLint *length) {
  std::vector<const char *> p(n);
  for (GLsizei i = 0; i < n; i++) p[i] = (const char *) (uintptr_t) text[i];
  glShaderSource(shader, n, p.data(), length);
}
static void g_bind_framebuffer(GLenum target, GLuint f) { glBindFramebuffer(target, f || !gl_surface ? f : gl_surface->fbo); }
static void g_get_integerv(GLenum what, GLint *v) {
  glGetIntegerv(what, v);
  if ((what == GL_FRAMEBUFFER_BINDING || what == GL_READ_FRAMEBUFFER_BINDING) && gl_surface && *v == (GLint) gl_surface->fbo) *v = 0;
}
static const char *g_gl_string(GLenum what) {
  if (!gl_now) return nullptr;
  if (what == GL_VERSION) return "OpenGL ES 2.0 (WjASM, WebGL 2)";
  if (what == GL_SHADING_LANGUAGE_VERSION) return "OpenGL ES GLSL ES 1.00";
  if (gl_here()) return (const char *) glGetString(what);
  GlGroup *g = gl_now->group;
  return what == GL_VENDOR ? g->vendor.c_str() : what == GL_RENDERER ? g->renderer.c_str() : what == GL_EXTENSIONS ? g->extensions.c_str() : nullptr;
}

// A GL call: made only where its WebGL context is (gl_elsewhere otherwise).
#define GLX(name, fn) add_thunk(#name, [](State *st) { \
    if (gl_here()) [[likely]] call_host(st, fn); \
    else gl_elsewhere(st, #name); \
  });
#define GL1(name) GLX(name, name)
#define GLDEL(name, kind) LIBC(#name, +[](GLsizei n, const GLuint *ids) { gl_delete(kind, n, ids); });
static void init_gles() {
  LIBC("eglGetDisplay", +[](uint64_t) { return (uint64_t) 1; });
  LIBC("eglInitialize", +[](uint64_t, EGLint *major, EGLint *minor) {
    if (major) *major = 1;
    if (minor) *minor = 4;
    return (EGLBoolean) EGL_TRUE;
  });
  LIBC("eglTerminate", +[](uint64_t) { return (EGLBoolean) EGL_TRUE; });
  LIBC("eglGetError", +[]() { EGLint e = egl_error; return egl_error = EGL_SUCCESS, e; });
  LIBC("eglBindAPI", +[](EGLenum api) { return (EGLBoolean) (api == EGL_OPENGL_ES_API ? EGL_TRUE : egl_fail(EGL_BAD_PARAMETER)); });
  LIBC("eglQueryString", +[](uint64_t, EGLint what) { return what == EGL_VERSION ? "1.4 WjASM" : what == EGL_VENDOR ? "WjASM" : what == EGL_CLIENT_APIS ? "OpenGL_ES" : ""; });
  LIBC("eglChooseConfig", g_choose_config);
  LIBC("eglGetConfigAttrib", +[](uint64_t, uint64_t, EGLint name, EGLint *v) { return *v = egl_attrib(name), (EGLBoolean) EGL_TRUE; });
  LIBC("eglCreateContext", +[](uint64_t, uint64_t, GlContext *share, const EGLint *) {
    auto *c = new GlContext{share ? share->group : new GlGroup};
    c->group->contexts++;
    return guest(c);
  });
  LIBC("eglDestroyContext", +[](uint64_t, GlContext *c) {  // (the WebGL context stays with its group)
    if (c != gl_now) delete c;
    return (EGLBoolean) EGL_TRUE;
  });
  LIBC("eglCreatePbufferSurface", +[](uint64_t, uint64_t, const EGLint *a) {
    auto *s = new GlSurface{1, 1, 0};
    for (; a && *a != EGL_NONE; a += 2) *a == EGL_WIDTH ? s->w = a[1] : *a == EGL_HEIGHT ? s->h = a[1] : 0;
    return guest(s);
  });
  LIBC("eglCreateWindowSurface", +[](uint64_t, uint64_t, uint64_t window, const EGLint *) {
    auto *s = new GlSurface{1, 1, window};
    if (ecv_window_size) ecv_window_size(window, &s->w, &s->h);
    if (s->w <= 0 || s->h <= 0) return delete s, egl_error = EGL_BAD_NATIVE_WINDOW, (uint64_t) 0;  // its view has gone
    return guest(s);
  });
  LIBC("eglDestroySurface", +[](uint64_t, GlSurface *s) {
    if (s == gl_surface) return (EGLBoolean) EGL_TRUE;
    if (s->fbo && gl_now && gl_now->group == s->group) {  // here, or for the owner to delete
      gl_delete(GL_KIND_FRAMEBUFFER, 1, &s->fbo), gl_delete(GL_KIND_RENDERBUFFER, 1, &s->color), gl_delete(GL_KIND_RENDERBUFFER, 1, &s->depth);
    } else if (s->fbo && s->group) {
      std::lock_guard<std::mutex> l(s->group->lock);
      s->group->doomed.insert(s->group->doomed.end(), {{GL_KIND_FRAMEBUFFER, s->fbo}, {GL_KIND_RENDERBUFFER, s->color}, {GL_KIND_RENDERBUFFER, s->depth}});
      s->group->pending = true;
    }
    delete s;
    return (EGLBoolean) EGL_TRUE;
  });
  LIBC("eglQuerySurface", +[](uint64_t, GlSurface *s, EGLint what, EGLint *v) {
    return *v = what == EGL_WIDTH ? s->w : what == EGL_HEIGHT ? s->h : 0, (EGLBoolean) EGL_TRUE;
  });
  LIBC("eglMakeCurrent", g_make_current);
  LIBC("eglGetCurrentContext", +[]() { return guest(gl_now); });
  LIBC("eglGetCurrentDisplay", +[]() { return (uint64_t) (gl_now ? 1 : 0); });
  LIBC("eglGetCurrentSurface", +[](EGLint) { return guest(gl_surface); });
  LIBC("eglSwapBuffers", g_swap);
  LIBC("eglSwapInterval", +[](uint64_t, EGLint) { return (EGLBoolean) EGL_TRUE; });
  LIBC("eglGetProcAddress", +[](const char *name) { return find_symbol(name); });

  GLX(glShaderSource, g_shader_source)
  GLX(glBindFramebuffer, g_bind_framebuffer)
  GLX(glGetIntegerv, g_get_integerv)
  LIBC("glGetString", g_gl_string);
  GLDEL(glDeleteTextures, GL_KIND_TEXTURE) GLDEL(glDeleteBuffers, GL_KIND_BUFFER) GLDEL(glDeleteFramebuffers, GL_KIND_FRAMEBUFFER)
  GLDEL(glDeleteRenderbuffers, GL_KIND_RENDERBUFFER)
  LIBC("glDeleteProgram", +[](GLuint id) { gl_delete(GL_KIND_PROGRAM, 1, &id); });
  LIBC("glDeleteShader", +[](GLuint id) { gl_delete(GL_KIND_SHADER, 1, &id); });
  LIBC("glGetError", +[]() { return gl_here() ? glGetError() : (GLenum) GL_NO_ERROR; });
  LIBC("glFlush", +[]() { if (gl_here()) glFlush(); });
  LIBC("glFinish", +[]() { if (gl_here()) glFinish(); });
  GL1(glActiveTexture) GL1(glAttachShader) GL1(glBindAttribLocation) GL1(glBindBuffer) GL1(glBindRenderbuffer) GL1(glBindTexture) GL1(glBlendColor)
  GL1(glBlendEquation) GL1(glBlendEquationSeparate) GL1(glBlendFunc) GL1(glBlendFuncSeparate) GL1(glBufferData) GL1(glBufferSubData)
  GL1(glCheckFramebufferStatus) GL1(glClear) GL1(glClearColor) GL1(glClearDepthf) GL1(glClearStencil) GL1(glColorMask) GL1(glCompileShader)
  GL1(glCopyTexImage2D) GL1(glCopyTexSubImage2D) GL1(glCreateProgram) GL1(glCreateShader) GL1(glCullFace)
  GL1(glDepthFunc)
  GL1(glDepthMask) GL1(glDepthRangef) GL1(glDetachShader) GL1(glDisable) GL1(glDisableVertexAttribArray) GL1(glDrawArrays) GL1(glDrawElements)
  GL1(glEnable) GL1(glEnableVertexAttribArray) GL1(glFramebufferRenderbuffer) GL1(glFramebufferTexture2D)
  GL1(glFrontFace) GL1(glGenBuffers) GL1(glGenFramebuffers) GL1(glGenRenderbuffers) GL1(glGenTextures) GL1(glGenerateMipmap)
  GL1(glGetAttribLocation) GL1(glGetBooleanv) GL1(glGetFloatv) GL1(glGetProgramInfoLog) GL1(glGetProgramiv)
  GL1(glGetShaderInfoLog) GL1(glGetShaderiv) GL1(glGetUniformLocation) GL1(glIsEnabled) GL1(glIsTexture) GL1(glLineWidth) GL1(glLinkProgram)
  GL1(glPixelStorei) GL1(glPolygonOffset) GL1(glReadPixels) GL1(glRenderbufferStorage) GL1(glScissor) GL1(glStencilFunc) GL1(glStencilMask)
  GL1(glStencilOp) GL1(glTexImage2D) GL1(glTexParameterf) GL1(glTexParameteri) GL1(glTexSubImage2D) GL1(glUniform1f) GL1(glUniform1fv)
  GL1(glUniform1i) GL1(glUniform2f) GL1(glUniform2fv) GL1(glUniform2i) GL1(glUniform3f) GL1(glUniform3fv) GL1(glUniform3i) GL1(glUniform4f)
  GL1(glUniform4fv) GL1(glUniform4i) GL1(glUniformMatrix2fv) GL1(glUniformMatrix3fv) GL1(glUniformMatrix4fv) GL1(glUseProgram)
  GL1(glValidateProgram) GL1(glVertexAttrib4f) GL1(glVertexAttribPointer) GL1(glViewport)
}
#undef GL1
#undef GLX
#undef GLDEL
