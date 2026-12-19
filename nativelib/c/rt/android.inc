// libandroid for the guest, after motu's packages/android/ndk: each family answers from the app's own Android, through the
// static methods of dev.motu.android.Ndk (its Java half, in the renderer). ecv_android_attach gives the class; ecv_onload
// finds it otherwise. Without it every call fails as the NDK says a failure looks, with one message.
//
// The looper here has no file descriptors (Emscripten has no epoll): what it waits for is inside the runtime.
// ALooper_addFd is therefore missing, and the build refuses a library that imports it.
#include <chrono>
#include <condition_variable>
#include <deque>

static JavaVM *host_vm;
static std::atomic<jclass> ndk_class{nullptr};

static JNIEnv *android_env() {  // this thread's, attached if need be; NULL without a JVM or the class
  JNIEnv *env = nullptr;
  if (!host_vm || !ndk_class) {
    static std::atomic<bool> said{false};
    if (!said.exchange(true)) say("libandroid: no dev.motu.android.Ndk here: its functions fail");
    return nullptr;
  }
  if (host_vm->GetEnv((void **) &env, JNI_VERSION_1_6) == JNI_OK) return env;
  JavaVMAttachArgs args = {JNI_VERSION_1_6, (char *) "native", nullptr};
  if (host_vm->AttachCurrentThreadAsDaemon((AttachOut) &env, &args) != JNI_OK) return nullptr;
  static pthread_key_t attached;
  static std::once_flag once;
  std::call_once(once, [] { pthread_key_create(&attached, [](void *) { host_vm->DetachCurrentThread(); }); });
  pthread_setspecific(attached, (void *) 1);
  return env;
}
static bool java_failed(JNIEnv *env) {
  if (!env->ExceptionCheck()) return false;
  env->ExceptionDescribe(), env->ExceptionClear();
  return true;
}
static jmethodID ndk_method(JNIEnv *env, const char *name, const char *sig) {
  jmethodID m = env->GetStaticMethodID(ndk_class, name, sig);
  if (!m) java_failed(env), say("libandroid: no Ndk.%s%s", name, sig);
  return m;
}
// Calls Ndk.name: an object (a local reference) or NULL.
template <typename... A>
static jobject ndk_object(JNIEnv *env, const char *name, const char *sig, A... a) {
  jmethodID m = ndk_method(env, name, sig);
  jobject r = m ? env->CallStaticObjectMethod(ndk_class, m, a...) : nullptr;
  return java_failed(env) ? nullptr : r;
}
template <typename... A>
static bool ndk_true(JNIEnv *env, const char *name, const char *sig, A... a) {
  jmethodID m = ndk_method(env, name, sig);
  bool r = m && env->CallStaticBooleanMethod(ndk_class, m, a...);
  return !java_failed(env) && r;
}
static std::string java_string(JNIEnv *env, jstring s) {
  const char *c = s ? env->GetStringUTFChars(s, nullptr) : nullptr;
  std::string r = c ? c : "";
  if (c) env->ReleaseStringUTFChars(s, c);
  return r;
}

// ---- assets and the configuration ----

struct AssetManager {
  jobject am;
};
struct Asset {
  std::vector<uint8_t> data;
  int64_t at = 0;
  int64_t left() const { return (int64_t) data.size() - at; }
};
struct AssetDir {
  std::vector<std::string> names;
  size_t at = 0;
};
LASTING static std::mutex android_lock;

static AssetManager *n_AAssetManager_fromJava(JNIEnv *env, jobject am) {  // one per Java object, for good
  LASTING static std::vector<AssetManager *> all;
  if (!am) return nullptr;
  std::lock_guard<std::mutex> g(android_lock);
  for (auto *m : all)
    if (env->IsSameObject(m->am, am)) return m;
  return all.emplace_back(new AssetManager{env->NewGlobalRef(am)});
}
static Asset *n_AAssetManager_open(AssetManager *m, const char *file, int) {  // (every mode reads the whole asset)
  JNIEnv *env = m && file ? android_env() : nullptr;
  if (!env) return nullptr;
  jstring name = env->NewStringUTF(file);
  auto bytes = (jbyteArray) ndk_object(env, "assetBytes", "(Landroid/content/res/AssetManager;Ljava/lang/String;)[B", m->am, name);
  env->DeleteLocalRef(name);
  if (!bytes) return nullptr;
  auto *a = new Asset;
  a->data.resize(env->GetArrayLength(bytes));
  env->GetByteArrayRegion(bytes, 0, (jsize) a->data.size(), (jbyte *) a->data.data());
  env->DeleteLocalRef(bytes);
  return a;
}
static AssetDir *n_AAssetManager_openDir(AssetManager *m, const char *dir) {
  JNIEnv *env = m ? android_env() : nullptr;
  if (!env) return nullptr;
  jstring name = env->NewStringUTF(dir ? dir : "");
  auto names = (jobjectArray) ndk_object(env, "assetFiles", "(Landroid/content/res/AssetManager;Ljava/lang/String;)[Ljava/lang/String;", m->am, name);
  env->DeleteLocalRef(name);
  if (!names) return nullptr;
  auto *d = new AssetDir;
  for (jsize i = 0, n = env->GetArrayLength(names); i < n; i++) {
    auto s = (jstring) env->GetObjectArrayElement(names, i);
    d->names.push_back(java_string(env, s));
    env->DeleteLocalRef(s);
  }
  env->DeleteLocalRef(names);
  return d;
}
static const char *n_AAssetDir_getNextFileName(AssetDir *d) { return d->at < d->names.size() ? d->names[d->at++].c_str() : nullptr; }
static void n_AAssetDir_rewind(AssetDir *d) { d->at = 0; }
static void n_AAssetDir_close(AssetDir *d) { delete d; }
static int n_AAsset_read(Asset *a, void *out, uint64_t n) {
  n = std::min<uint64_t>(n, a->left());
  memcpy(out, a->data.data() + a->at, n);
  a->at += n;
  return (int) n;
}
static int64_t n_AAsset_seek(Asset *a, int64_t offset, int whence) {
  int64_t to = whence == SEEK_SET ? offset : whence == SEEK_CUR ? a->at + offset : whence == SEEK_END ? (int64_t) a->data.size() + offset : -1;
  return to < 0 || to > (int64_t) a->data.size() ? -1 : a->at = to;
}
static int64_t n_AAsset_getLength(Asset *a) { return a->data.size(); }
static int64_t n_AAsset_getRemainingLength(Asset *a) { return a->left(); }
static const void *n_AAsset_getBuffer(Asset *a) { return a->data.data(); }
static int n_AAsset_isAllocated(Asset *) { return 1; }
static void n_AAsset_close(Asset *a) { delete a; }

enum {  // Ndk.configuration's order, then the language and the country, two letters each
  CFG_Mcc, CFG_Mnc, CFG_Orientation, CFG_Touchscreen, CFG_Density, CFG_Keyboard, CFG_Navigation, CFG_KeysHidden, CFG_NavHidden,
  CFG_SdkVersion, CFG_ScreenSize, CFG_ScreenLong, CFG_UiModeType, CFG_UiModeNight, CFG_ScreenWidthDp, CFG_ScreenHeightDp,
  CFG_SmallestScreenWidthDp, CFG_LayoutDirection, CFG_ScreenRound, CFG_WideColorGamut, CFG_Hdr, CFG_LETTERS, CFG_N = CFG_LETTERS + 4
};
struct Config {
  jint v[CFG_N] = {};
};
static Config *n_AConfiguration_new() { return new Config; }
static void n_AConfiguration_delete(Config *c) { delete c; }
static void n_AConfiguration_copy(Config *to, const Config *from) { *to = *from; }
static void n_AConfiguration_fromAssetManager(Config *c, AssetManager *m) {
  JNIEnv *env = android_env();
  if (!env) return;
  auto a = (jintArray) ndk_object(env, "configuration", "(Landroid/content/res/AssetManager;)[I", m ? m->am : nullptr);
  if (!a) return;
  env->GetIntArrayRegion(a, 0, std::min<jsize>(CFG_N, env->GetArrayLength(a)), c->v);
  env->DeleteLocalRef(a);
}

// ---- windows ----

struct Window {
  int refs;
  jobject surface;
  int32_t width, height, format;  // ANativeWindow_setBuffersGeometry's; 0: the surface's own
  std::vector<uint8_t> bits;      // while locked
  int32_t w, h, f;
};
struct WindowBuffer {  // the guest's ANativeWindow_Buffer
  int32_t width, height, stride, format;
  uint64_t bits;
  uint32_t reserved[6];
};
enum { WINDOW_RGBA = 1, WINDOW_RGB_565 = 4 };
LASTING static std::vector<Window *> windows;

static Window *n_ANativeWindow_fromSurface(JNIEnv *env, jobject surface) {  // one per Surface, acquired once more each time
  if (!surface) return nullptr;
  std::lock_guard<std::mutex> g(android_lock);
  for (auto *w : windows)
    if (env->IsSameObject(w->surface, surface)) return w->refs++, w;
  return windows.emplace_back(new Window{1, env->NewGlobalRef(surface)});
}
static jobject n_ANativeWindow_toSurface(JNIEnv *env, Window *w) { return w ? env->NewLocalRef(w->surface) : nullptr; }
static void n_ANativeWindow_acquire(Window *w) {
  std::lock_guard<std::mutex> g(android_lock);
  w->refs++;
}
static void n_ANativeWindow_release(Window *w) {
  {
    std::lock_guard<std::mutex> g(android_lock);
    if (--w->refs) return;
    std::erase(windows, w);
  }
  if (JNIEnv *env = android_env()) env->DeleteGlobalRef(w->surface);
  delete w;
}
static void window_size(Window *w, int *width, int *height) {
  jint v[2] = {-1, -1};
  if (w->width) v[0] = w->width, v[1] = w->height;
  else if (JNIEnv *env = android_env())
    if (auto a = (jintArray) ndk_object(env, "surfaceSize", "(Landroid/view/Surface;)[I", w->surface))
      env->GetIntArrayRegion(a, 0, 2, v), env->DeleteLocalRef(a);
  *width = v[0], *height = v[1];
}
static int n_ANativeWindow_getWidth(Window *w) { int x, y; return window_size(w, &x, &y), x; }
static int n_ANativeWindow_getHeight(Window *w) { int x, y; return window_size(w, &x, &y), y; }
static int n_ANativeWindow_getFormat(Window *w) { return w->format ? w->format : WINDOW_RGBA; }
static int n_ANativeWindow_setBuffersGeometry(Window *w, int width, int height, int format) {
  if (!width != !height) return -EINVAL;
  return w->width = width, w->height = height, w->format = format, 0;
}
static bool window_post(Window *w, uint8_t *bits, int width, int height, int format) {  // Android's bytes: R first
  JNIEnv *env = android_env();
  if (!env) return false;
  const size_t size = (size_t) width * height * (format == WINDOW_RGB_565 ? 2 : 4);
  static const bool swap = ndk_true(env, "bitmapSwapsRB", "()Z");  // a Bitmap's may be B first
  if (swap && format != WINDOW_RGB_565)
    for (uint8_t *p = bits; p < bits + size; p += 4) std::swap(p[0], p[2]);
  jobject buffer = env->NewDirectByteBuffer(bits, (jlong) size);
  bool ok = buffer && ndk_true(env, "post", "(Landroid/view/Surface;Ljava/nio/ByteBuffer;III)Z", w->surface, buffer, (jint) width, (jint) height, (jint) format);
  env->DeleteLocalRef(buffer);
  return ok;
}
static int n_ANativeWindow_lock(Window *w, WindowBuffer *out, int32_t *dirty) {
  if (!w->bits.empty()) return -EINVAL;
  window_size(w, &w->w, &w->h), w->f = n_ANativeWindow_getFormat(w);
  if (w->w <= 0 || w->h <= 0) return -ENODEV;  // no view has made it yet
  w->bits.assign((size_t) w->w * w->h * (w->f == WINDOW_RGB_565 ? 2 : 4), 0);
  *out = {w->w, w->h, w->w, w->f, guest(w->bits.data()), {}};
  if (dirty) dirty[0] = dirty[1] = 0, dirty[2] = w->w, dirty[3] = w->h;  // all of it is new
  return 0;
}
static int n_ANativeWindow_unlockAndPost(Window *w) {
  if (w->bits.empty()) return -EINVAL;
  bool ok = window_post(w, w->bits.data(), w->w, w->h, w->f);
  w->bits.clear();
  return ok ? 0 : -1;
}
#ifdef ECV_GLES
static void egl_window_size(uint64_t window, int *w, int *h) { window_size((Window *) (uintptr_t) window, w, h); }
static void egl_window_post(uint64_t window, int w, int h, const void *rgba) {  // from the bottom up
  thread_local std::vector<uint8_t> rows;
  const size_t line = (size_t) w * 4;
  rows.resize(line * h);
  for (int y = 0; y < h; y++) memcpy(&rows[line * y], (const uint8_t *) rgba + line * (h - 1 - y), line);
  window_post((Window *) (uintptr_t) window, rows.data(), w, h, WINDOW_RGBA);
}
#endif

// ---- the looper ----

enum { POLL_WAKE = -1, POLL_CALLBACK = -2, POLL_TIMEOUT = -3, POLL_ERROR = -4 };
struct LooperSource {
  int fd, ident;  // (fd: a number of its own, not a descriptor)
  uint64_t callback, data;
  std::function<bool()> ready;
};
struct LooperReady {
  int fd, ident;
  uint64_t callback, data;
};
struct GuestLooper {
  std::atomic<int> refs{1};
  bool plain;  // sources without a callback are allowed
  std::mutex lock;
  std::condition_variable changed;
  bool woken = false;
  std::vector<LooperSource> sources;
  std::deque<LooperReady> found;  // the last poll's, handed out one per pollOnce
};
static void n_ALooper_acquire(GuestLooper *l) { l->refs++; }
static void n_ALooper_release(GuestLooper *l) { if (!--l->refs) delete l; }
struct ThreadLooper {
  GuestLooper *l = nullptr;
  ~ThreadLooper() { if (l) n_ALooper_release(l); }
};
static thread_local ThreadLooper my_looper;
static GuestLooper *n_ALooper_forThread() { return my_looper.l; }
static GuestLooper *n_ALooper_prepare(int options) {
  if (!my_looper.l) my_looper.l = new GuestLooper, my_looper.l->plain = options & 1;
  return my_looper.l;
}
static void looper_notify(GuestLooper *l, bool wake) {
  std::lock_guard<std::mutex> g(l->lock);
  l->woken |= wake;
  l->changed.notify_all();
}
static void n_ALooper_wake(GuestLooper *l) { looper_notify(l, true); }
static void looper_remove(GuestLooper *l, int fd) {
  std::lock_guard<std::mutex> g(l->lock);
  std::erase_if(l->sources, [&](auto &s) { return s.fd == fd; });
  std::erase_if(l->found, [&](auto &s) { return s.fd == fd; });
}
static int looper_wait(GuestLooper *l, int ms) {
  std::vector<LooperReady> calls;
  {
    std::unique_lock<std::mutex> g(l->lock);
    l->found.clear();
    auto any = [&] { return l->woken || std::any_of(l->sources.begin(), l->sources.end(), [](auto &s) { return s.ready(); }); };
    if (ms < 0) l->changed.wait(g, any);
    else if (!l->changed.wait_for(g, std::chrono::milliseconds(ms), any)) return POLL_TIMEOUT;
    l->woken = false;
    for (auto &s : l->sources)
      if (s.ready()) (s.callback ? (void) calls.push_back({s.fd, s.ident, s.callback, s.data}) : (void) l->found.push_back({s.fd, s.ident, 0, s.data}));
  }
  for (auto &c : calls)  // outside the lock: one may change the looper
    if (!(int) guest_call(c.callback, (uint64_t) c.fd, 1 /* ALOOPER_EVENT_INPUT */, c.data)) looper_remove(l, c.fd);
  return calls.empty() ? POLL_WAKE : POLL_CALLBACK;
}
static int n_ALooper_pollOnce(int ms, int *fd, int *events, uint64_t *data) {
  GuestLooper *l = my_looper.l;
  if (!l) return POLL_ERROR;
  auto out = [&](int f, int e, uint64_t d) {
    if (fd) *fd = f;
    if (events) *events = e;
    if (data) *data = d;
  };
  for (int r = 0;; r = looper_wait(l, ms)) {
    if (!l->found.empty()) {
      LooperReady s = l->found.front();
      l->found.pop_front();
      return out(s.fd, 1, s.data), s.ident;
    }
    if (r) return out(0, 0, 0), r;
  }
}
static int n_ALooper_pollAll(int ms, int *fd, int *events, uint64_t *data) {
  auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(ms, 0));
  for (;;) {
    int r = n_ALooper_pollOnce(ms, fd, events, data);
    if (r != POLL_CALLBACK) return r;
    if (ms > 0) {
      ms = (int) std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
      if (ms <= 0) return POLL_TIMEOUT;
    }
  }
}

// ---- sensors: a queue is a listener on the app's SensorManager ----

struct SensorEvent {  // the NDK's ASensorEvent, the same on both sides
  int32_t version, sensor, type, reserved0;
  int64_t timestamp;
  float data[16];
  uint32_t flags;
  int32_t reserved1[3];
};
static_assert(sizeof(SensorEvent) == 104);
struct Sensor {
  int type;
  std::string name, vendor, kind;
  float resolution, range;
  int min_delay, mode, fifo, fifo_reserved, wakes;
};
struct SensorQueue {
  std::mutex lock;
  std::deque<SensorEvent> events;
  GuestLooper *looper;
  jobject listener;
  int fd;
};
static const size_t SENSOR_QUEUE = 512;
static uint64_t n_ASensorManager_getInstance() { return 1; }
static uint64_t n_ASensorManager_getInstanceForPackage(const char *) { return 1; }
static const Sensor *n_ASensorManager_getDefaultSensor(uint64_t, int type) {
  LASTING static std::map<int, Sensor *> known;
  std::lock_guard<std::mutex> g(android_lock);
  if (auto it = known.find(type); it != known.end()) return it->second;
  JNIEnv *env = android_env();
  auto a = env ? (jobjectArray) ndk_object(env, "sensorInfo", "(I)[Ljava/lang/String;", (jint) type) : nullptr;
  if (!a) return nullptr;
  std::string v[10];
  for (jsize i = 0; i < 10 && i < env->GetArrayLength(a); i++) {
    auto s = (jstring) env->GetObjectArrayElement(a, i);
    v[i] = java_string(env, s);
    env->DeleteLocalRef(s);
  }
  env->DeleteLocalRef(a);
  auto f = [&](int i) { return strtof(v[i].c_str(), nullptr); };
  auto n = [&](int i) { return atoi(v[i].c_str()); };
  return known[type] = new Sensor{type, v[0], v[1], v[2], f(3), f(5), n(4), n(6), n(7), n(8), n(9)};
}
static const char *n_ASensor_getName(const Sensor *s) { return s->name.c_str(); }
static const char *n_ASensor_getVendor(const Sensor *s) { return s->vendor.c_str(); }
static const char *n_ASensor_getStringType(const Sensor *s) { return s->kind.c_str(); }
static int n_ASensor_getType(const Sensor *s) { return s->type; }
static float n_ASensor_getResolution(const Sensor *s) { return s->resolution; }
static int n_ASensor_getMinDelay(const Sensor *s) { return s->min_delay; }
static void JNICALL sensor_event(JNIEnv *env, jclass, jlong queue, jint type, jint accuracy, jlong time, jfloatArray values) {
  auto *q = (SensorQueue *) (uintptr_t) queue;
  SensorEvent e = {(int32_t) sizeof e, type, type, 0, time, {}, 0, {}};
  env->GetFloatArrayRegion(values, 0, std::min<jsize>(16, env->GetArrayLength(values)), e.data);
  if (type >= 1 && type <= 4) ((int8_t *) e.data)[12] = (int8_t) accuracy;  // ASensorVector's status
  {
    std::lock_guard<std::mutex> g(q->lock);
    if (q->events.size() == SENSOR_QUEUE) q->events.pop_front();
    q->events.push_back(e);
  }
  looper_notify(q->looper, false);
}
static bool sensor_call(SensorQueue *q, const char *what, int type, int us) {
  JNIEnv *env = android_env();
  return env && ndk_true(env, what, "(Ljava/lang/Object;II)Z", q->listener, (jint) type, (jint) us);
}
static SensorQueue *n_ASensorManager_createEventQueue(uint64_t, GuestLooper *l, int ident, uint64_t callback, uint64_t data) {
  static std::atomic<int> fds{1 << 20};
  JNIEnv *env = l ? android_env() : nullptr;
  if (!env || (!callback && (!l->plain || ident < 0))) return nullptr;
  auto *q = new SensorQueue;
  q->looper = l, q->fd = fds++;
  jobject listener = ndk_object(env, "sensorQueue", "(J)Ljava/lang/Object;", (jlong) (uintptr_t) q);
  if (!listener) return delete q, nullptr;
  q->listener = env->NewGlobalRef(listener);
  env->DeleteLocalRef(listener);
  n_ALooper_acquire(l);
  std::lock_guard<std::mutex> g(l->lock);
  l->sources.push_back({q->fd, callback ? POLL_CALLBACK : ident, callback, data, [q] {
    std::lock_guard<std::mutex> g(q->lock);
    return !q->events.empty();
  }});
  return q;
}
static int n_ASensorManager_destroyEventQueue(uint64_t, SensorQueue *q) {
  sensor_call(q, "sensorClose", 0, 0);
  looper_remove(q->looper, q->fd);
  n_ALooper_release(q->looper);
  if (JNIEnv *env = android_env()) env->DeleteGlobalRef(q->listener);
  delete q;
  return 0;
}
static int sensor_do(SensorQueue *q, const Sensor *s, const char *what, int us) { return !s ? -EINVAL : sensor_call(q, what, s->type, us) ? 0 : -1; }
static int n_ASensorEventQueue_enableSensor(SensorQueue *q, const Sensor *s) { return sensor_do(q, s, "sensorEnable", 200000); }
static int n_ASensorEventQueue_registerSensor(SensorQueue *q, const Sensor *s, int us, int64_t) { return sensor_do(q, s, "sensorEnable", us); }
static int n_ASensorEventQueue_disableSensor(SensorQueue *q, const Sensor *s) { return sensor_do(q, s, "sensorDisable", 0); }
static int n_ASensorEventQueue_setEventRate(SensorQueue *q, const Sensor *s, int us) { return sensor_do(q, s, "sensorRate", us); }
static int n_ASensorEventQueue_hasEvents(SensorQueue *q) {
  std::lock_guard<std::mutex> g(q->lock);
  return !q->events.empty();
}
static int64_t n_ASensorEventQueue_getEvents(SensorQueue *q, SensorEvent *out, uint64_t max) {
  std::lock_guard<std::mutex> g(q->lock);
  int64_t n = 0;
  for (; (uint64_t) n < max && !q->events.empty(); n++) out[n] = q->events.front(), q->events.pop_front();
  return n;
}

// Gives the class (a reference of any kind) whose static methods answer.
void ecv_android_attach(JNIEnv *env, jclass ndk) {
  if (!ndk || ndk_class) return;
  env->GetJavaVM(&host_vm);
  JNINativeMethod m = {(char *) "sensorEvent", (char *) "(JIIJ[F)V", (void *) sensor_event};
  if (env->RegisterNatives(ndk, &m, 1)) java_failed(env);
  ndk_class = (jclass) env->NewGlobalRef(ndk);
}
static void android_onload(JavaVM *vm) {
  host_vm = vm;
  JNIEnv *env = nullptr;
  if (ndk_class || vm->GetEnv((void **) &env, JNI_VERSION_1_6) != JNI_OK) return;
  jclass c = env->FindClass("dev/motu/android/Ndk");
  if (!c) return env->ExceptionClear();
  ecv_android_attach(env, c);
  env->DeleteLocalRef(c);
}

// What only a NativeActivity is given: an input queue, its events, itself. WjASM has none, so nothing can pass one here.
#define NOT_HERE(f) add_thunk(#f, [](State *) { die(#f ": no NativeActivity here, so no input queue or events from one"); })
#define NDK(f) LIBC(#f, n_##f)
#define CFG(F) \
  LIBC("AConfiguration_get" #F, +[](const Config *c) { return (int) c->v[CFG_##F]; }); \
  LIBC("AConfiguration_set" #F, +[](Config *c, int v) { c->v[CFG_##F] = v; })
static void init_android() {
  NDK(AAssetManager_fromJava); NDK(AAssetManager_open); NDK(AAssetManager_openDir); NDK(AAssetDir_getNextFileName);
  NDK(AAssetDir_rewind); NDK(AAssetDir_close); NDK(AAsset_read); NDK(AAsset_seek); NDK(AAsset_getLength);
  NDK(AAsset_getRemainingLength); NDK(AAsset_getBuffer); NDK(AAsset_isAllocated); NDK(AAsset_close);
  LIBC("AAsset_seek64", n_AAsset_seek);
  LIBC("AAsset_getLength64", n_AAsset_getLength);
  LIBC("AAsset_getRemainingLength64", n_AAsset_getRemainingLength);
  NDK(AConfiguration_new); NDK(AConfiguration_delete); NDK(AConfiguration_copy); NDK(AConfiguration_fromAssetManager);
  CFG(Mcc); CFG(Mnc); CFG(Orientation); CFG(Touchscreen); CFG(Density); CFG(Keyboard); CFG(Navigation); CFG(KeysHidden);
  CFG(NavHidden); CFG(SdkVersion); CFG(ScreenSize); CFG(ScreenLong); CFG(UiModeType); CFG(UiModeNight); CFG(ScreenWidthDp);
  CFG(ScreenHeightDp); CFG(SmallestScreenWidthDp); CFG(LayoutDirection); CFG(ScreenRound);
  LIBC("AConfiguration_getLanguage", +[](const Config *c, char *out) { out[0] = (char) c->v[CFG_LETTERS], out[1] = (char) c->v[CFG_LETTERS + 1]; });
  LIBC("AConfiguration_getCountry", +[](const Config *c, char *out) { out[0] = (char) c->v[CFG_LETTERS + 2], out[1] = (char) c->v[CFG_LETTERS + 3]; });
  NDK(ANativeWindow_fromSurface); NDK(ANativeWindow_toSurface); NDK(ANativeWindow_acquire); NDK(ANativeWindow_release);
  NDK(ANativeWindow_getWidth); NDK(ANativeWindow_getHeight); NDK(ANativeWindow_getFormat); NDK(ANativeWindow_setBuffersGeometry);
  NDK(ANativeWindow_lock); NDK(ANativeWindow_unlockAndPost);
  NDK(ALooper_forThread); NDK(ALooper_prepare); NDK(ALooper_acquire); NDK(ALooper_release); NDK(ALooper_wake);
  NDK(ALooper_pollOnce); NDK(ALooper_pollAll);
  NDK(ASensorManager_getInstance); NDK(ASensorManager_getInstanceForPackage); NDK(ASensorManager_getDefaultSensor);
  NDK(ASensorManager_createEventQueue); NDK(ASensorManager_destroyEventQueue); NDK(ASensor_getName); NDK(ASensor_getVendor);
  NDK(ASensor_getStringType); NDK(ASensor_getType); NDK(ASensor_getResolution); NDK(ASensor_getMinDelay);
  NDK(ASensorEventQueue_enableSensor); NDK(ASensorEventQueue_registerSensor); NDK(ASensorEventQueue_disableSensor);
  NDK(ASensorEventQueue_setEventRate); NDK(ASensorEventQueue_hasEvents); NDK(ASensorEventQueue_getEvents);
  NOT_HERE(ANativeActivity_finish); NOT_HERE(ANativeActivity_setWindowFlags);
  NOT_HERE(AInputQueue_attachLooper); NOT_HERE(AInputQueue_detachLooper); NOT_HERE(AInputQueue_finishEvent);
  NOT_HERE(AInputQueue_getEvent); NOT_HERE(AInputQueue_preDispatchEvent);
  NOT_HERE(AInputEvent_getDeviceId); NOT_HERE(AInputEvent_getSource); NOT_HERE(AInputEvent_getType);
  NOT_HERE(AKeyEvent_getAction); NOT_HERE(AKeyEvent_getDownTime); NOT_HERE(AKeyEvent_getEventTime); NOT_HERE(AKeyEvent_getFlags);
  NOT_HERE(AKeyEvent_getKeyCode); NOT_HERE(AKeyEvent_getMetaState); NOT_HERE(AKeyEvent_getRepeatCount); NOT_HERE(AKeyEvent_getScanCode);
  NOT_HERE(AMotionEvent_getAction); NOT_HERE(AMotionEvent_getAxisValue); NOT_HERE(AMotionEvent_getDownTime);
  NOT_HERE(AMotionEvent_getEdgeFlags); NOT_HERE(AMotionEvent_getEventTime); NOT_HERE(AMotionEvent_getMetaState);
  NOT_HERE(AMotionEvent_getPointerCount); NOT_HERE(AMotionEvent_getPointerId); NOT_HERE(AMotionEvent_getPressure);
  NOT_HERE(AMotionEvent_getSize); NOT_HERE(AMotionEvent_getX); NOT_HERE(AMotionEvent_getXPrecision); NOT_HERE(AMotionEvent_getY);
  NOT_HERE(AMotionEvent_getYPrecision);
#ifdef ECV_GLES
  if (!ecv_window_size) ecv_window_size = egl_window_size, ecv_window_post = egl_window_post;
#endif
}
#undef NDK
#undef CFG
#undef NOT_HERE
