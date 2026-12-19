// What an app's native code asks of libandroid and of JNI (test/ndk/nativelib/NdkTest.java gives it the Java side).
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <android/configuration.h>
#include <android/looper.h>
#include <android/native_window_jni.h>
#include <android/sensor.h>
#include <jni.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static char report[8192];
static void check(int ok, const char *what, const char *fmt, ...) {
  char got[400];
  va_list ap;
  va_start(ap, fmt), vsnprintf(got, sizeof got, fmt, ap), va_end(ap);
  size_t n = strlen(report);
  snprintf(report + n, sizeof report - n, "%s %s%s%s\n", ok ? "ok  " : "FAIL", what, ok ? "" : ": ", ok ? "" : got);
}
static JavaVM *vm;

static void *waker(void *l) { return usleep(40000), ALooper_wake(l), NULL; }
static int calls;
static int on_sensor(int fd, int events, void *data) {
  ASensorEvent e[8];
  int n = (int) ASensorEventQueue_getEvents(*(ASensorEventQueue **) data, e, 8);
  calls += n * (events == ALOOPER_EVENT_INPUT);
  return 1;
}
static void *attached(void *cls) {
  JNIEnv *env = NULL;
  JavaVMAttachArgs args = {JNI_VERSION_1_6, "from-native", NULL};
  int before = (*vm)->GetEnv(vm, (void **) &env, JNI_VERSION_1_6);
  int r = (*vm)->AttachCurrentThread(vm, &env, &args);
  jstring s = (*env)->CallStaticObjectMethod(env, cls, (*env)->GetStaticMethodID(env, cls, "threadName", "()Ljava/lang/String;"));
  const char *c = (*env)->GetStringUTFChars(env, s, NULL);
  check(before == JNI_EDETACHED && r == JNI_OK && !strcmp(c, "from-native"), "a native thread attached", "%d %d %s", before, r, c);
  (*env)->ReleaseStringUTFChars(env, s, c);
  r = (*vm)->DetachCurrentThread(vm);
  check(r == 0 && (*vm)->GetEnv(vm, (void **) &env, JNI_VERSION_1_6) == JNI_EDETACHED, "and detached", "%d", r);
  return NULL;
}
static jobject variadic(JNIEnv *env, jobject o, jmethodID m, ...) {
  va_list ap;
  va_start(ap, m);
  jobject r = (*env)->CallObjectMethodV(env, o, m, ap);
  va_end(ap);
  return r;
}

static void jni(JNIEnv *env, jclass cls) {
  check((*env)->GetJavaVM(env, &vm) == 0 && vm, "GetJavaVM", "%p", vm);
  jmethodID make = (*env)->GetMethodID(env, cls, "<init>", "(Ljava/lang/String;JD)V");
  jobject o = (*env)->NewObject(env, cls, make, (*env)->NewStringUTF(env, "it"), (jlong) 1 << 40, 0.25);
  jmethodID mix = (*env)->GetMethodID(env, cls, "mix", "(ZBCSIJFDLjava/lang/String;[IFI)Ljava/lang/String;");
  jintArray array = (*env)->NewIntArray(env, 5);
  jstring text = (*env)->NewStringUTF(env, "text");
  const char *want = "it true -5 Z -300 70000 -9000000000 1.5 2.25 text 5 -0.5 42 1.09951162777625E12";
  jvalue v[12] = {{.z = 1}, {.b = -5}, {.c = 'Z'}, {.s = -300}, {.i = 70000}, {.j = -9000000000}, {.f = 1.5f}, {.d = 2.25}, {.l = text}, {.l = array}, {.f = -0.5f}, {.i = 42}};
  jstring r[3] = {(*env)->CallObjectMethod(env, o, mix, 1, -5, 'Z', -300, 70000, -9000000000, 1.5, 2.25, text, array, -0.5, 42),
                  variadic(env, o, mix, 1, -5, 'Z', -300, 70000, -9000000000, 1.5, 2.25, text, array, -0.5, 42),
                  (*env)->CallObjectMethodA(env, o, mix, v)};
  const char *how[3] = {"a call with 12 arguments", "the same from a va_list", "the same from an array"};
  for (int i = 0; i < 3; i++) {
    const char *c = r[i] ? (*env)->GetStringUTFChars(env, r[i], NULL) : "null";
    check(!strcmp(c, want), how[i], "%s", c);
  }
  jlong sum = (*env)->CallStaticLongMethod(env, cls, (*env)->GetStaticMethodID(env, cls, "add", "(IJ)J"), -7, (jlong) 1 << 33);
  jfloat half = (*env)->CallStaticFloatMethod(env, cls, (*env)->GetStaticMethodID(env, cls, "half", "(F)F"), 5.0f);
  check(sum == ((jlong) 1 << 33) - 7 && half == 2.5f, "long and float results", "%lld %g", (long long) sum, half);
  (*env)->CallStaticVoidMethod(env, cls, (*env)->GetStaticMethodID(env, cls, "fail", "(Ljava/lang/String;)V"), text);
  jthrowable t = (*env)->ExceptionOccurred(env);
  (*env)->ExceptionClear(env);
  check(t && (*env)->IsInstanceOf(env, t, (*env)->FindClass(env, "java/lang/IllegalStateException")), "a Java exception", "%p", t);
  static char memory[16] = "direct";
  jobject buffer = (*env)->NewDirectByteBuffer(env, memory, 16);
  check((*env)->GetDirectBufferAddress(env, buffer) == memory && (*env)->GetDirectBufferCapacity(env, buffer) == 16, "a direct buffer", "");
  pthread_t th;
  pthread_create(&th, NULL, attached, (*env)->NewGlobalRef(env, cls)), pthread_join(th, NULL);
}

static void assets(JNIEnv *env, jobject jam) {
  AAssetManager *am = AAssetManager_fromJava(env, jam);
  check(am && am == AAssetManager_fromJava(env, jam), "one asset manager", "%p", am);
  AAsset *a = AAssetManager_open(am, "data/a.bin", AASSET_MODE_STREAMING);
  unsigned char b[600];
  int n = AAsset_read(a, b, 600), ok = n == 600;
  for (int i = 0; i < n; i++) ok &= b[i] == (unsigned char) (i * 7);
  check(ok && AAsset_getLength(a) == 1000 && AAsset_getRemainingLength(a) == 400, "reading an asset", "%d %ld", n, (long) AAsset_getLength(a));
  n = AAsset_read(a, b, 600);
  int end = AAsset_read(a, b, 600);
  long at = AAsset_seek(a, -10, SEEK_END), bad = AAsset_seek(a, 5000, SEEK_SET);
  int tail = AAsset_read(a, b, 600);
  check(n == 400 && end == 0 && at == 990 && bad == -1 && tail == 10 && b[9] == (unsigned char) (999 * 7), "its end, and seeking", "%d %d %ld %ld %d", n, end, at, bad, tail);
  AAsset_close(a);
  a = AAssetManager_open(am, "empty", AASSET_MODE_BUFFER);
  check(a && AAsset_getLength(a) == 0 && AAsset_read(a, b, 5) == 0 && !AAssetManager_open(am, "missing", 0), "an empty one, a missing one", "%p", a);
  AAsset_close(a);
  AAssetDir *d = AAssetManager_openDir(am, "data");
  const char *x = AAssetDir_getNextFileName(d), *y = AAssetDir_getNextFileName(d);
  check(x && y && !strcmp(x, "a.bin") && !strcmp(y, "b.txt") && !AAssetDir_getNextFileName(d), "a folder", "%s %s", x, y);
  AAssetDir_close(d);
  AConfiguration *c = AConfiguration_new();
  AConfiguration_fromAssetManager(c, am);
  char l[3] = "", k[3] = "";
  AConfiguration_getLanguage(c, l), AConfiguration_getCountry(c, k);
  check(AConfiguration_getDensity(c) == 104 && AConfiguration_getSdkVersion(c) == 109 && AConfiguration_getScreenWidthDp(c) == 114 && !strcmp(l, "fr") && !strcmp(k, "CA"),
        "the configuration", "%d %d %d %s %s", AConfiguration_getDensity(c), AConfiguration_getSdkVersion(c), AConfiguration_getScreenWidthDp(c), l, k);
  AConfiguration_delete(c);
}

static void window(JNIEnv *env, jobject surface) {
  ANativeWindow *w = ANativeWindow_fromSurface(env, surface);
  ANativeWindow_Buffer b;
  int same = ANativeWindow_fromSurface(env, surface) == w;
  ANativeWindow_release(w);
  int r = ANativeWindow_lock(w, &b, NULL), twice = ANativeWindow_lock(w, &b, NULL);
  check(same && r == 0 && twice != 0 && b.width == 64 && b.height == 48 && b.stride == 64 && b.format == 1 && ANativeWindow_getWidth(w) == 64,
        "a window, locked", "%d %d %d %dx%d %d %d", same, r, twice, b.width, b.height, b.stride, b.format);
  for (int y = 0; y < b.height; y++)
    for (int x = 0; x < b.width; x++) {
      unsigned char *p = (unsigned char *) b.bits + 4 * (y * b.stride + x);
      p[0] = x, p[1] = y, p[2] = 7, p[3] = 255;
    }
  r = ANativeWindow_unlockAndPost(w);
  check(r == 0 && ANativeWindow_unlockAndPost(w) != 0, "and posted", "%d", r);
  check((*env)->IsSameObject(env, ANativeWindow_toSurface(env, w), surface), "its Surface", "");
  ANativeWindow_release(w);
}

static void looper(void) {
  int fd = -9, ev = -9, none = ALooper_pollOnce(0, NULL, NULL, NULL);
  void *data = &fd;
  ALooper *before = ALooper_forThread(), *l = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
  check(!before && l && ALooper_forThread() == l && none == ALOOPER_POLL_ERROR, "a looper", "%p %p %d", before, l, none);
  int timeout = ALooper_pollOnce(20, &fd, &ev, &data);
  pthread_t t;
  pthread_create(&t, NULL, waker, l);
  int woken = ALooper_pollOnce(-1, NULL, NULL, NULL);
  pthread_join(t, NULL);
  ALooper_wake(l);
  int at_once = ALooper_pollOnce(-1, NULL, NULL, NULL), then = ALooper_pollOnce(0, NULL, NULL, NULL);
  check(timeout == ALOOPER_POLL_TIMEOUT && woken == ALOOPER_POLL_WAKE && at_once == ALOOPER_POLL_WAKE && then == ALOOPER_POLL_TIMEOUT && !data,
        "timeouts and wakes", "%d %d %d %d", timeout, woken, at_once, then);

  ASensorManager *m = ASensorManager_getInstanceForPackage("x");
  const ASensor *s = ASensorManager_getDefaultSensor(m, ASENSOR_TYPE_ACCELEROMETER);
  check(s && !ASensorManager_getDefaultSensor(m, 2) && ASensor_getMinDelay(s) == 10000 && !strcmp(ASensor_getName(s), "Accel") && ASensor_getResolution(s) == 0.5f,
        "a sensor", "%p", s);
  int mark;
  ASensorEventQueue *q = ASensorManager_createEventQueue(m, l, 3, NULL, &mark);
  int on = ASensorEventQueue_enableSensor(q, s), rate = ASensorEventQueue_setEventRate(q, s, 5000), n = 0, id = 0;
  ASensorEvent e[8];
  while (n < 3 && (id = ALooper_pollOnce(2000, &fd, &ev, &data)) == 3) n += (int) ASensorEventQueue_getEvents(q, e + n, 8 - n);
  check(on == 0 && rate == 0 && n == 3 && id == 3 && data == &mark && ev == 1 && e[2].timestamp == ((1LL << 40) | 3) && e[2].acceleration.x == 3 && e[2].acceleration.y == 3.5f &&
            e[2].type == 1 && e[2].acceleration.status == 3, "its events", "%d %d %d %d %g", on, rate, n, id, e[2].acceleration.y);
  check(ASensorEventQueue_disableSensor(q, s) == 0 && ASensorManager_destroyEventQueue(m, q) == 0 && ALooper_pollOnce(0, NULL, NULL, NULL) == ALOOPER_POLL_TIMEOUT, "stopped", "");
  static ASensorEventQueue *q2;
  q2 = ASensorManager_createEventQueue(m, l, 0, on_sensor, &q2);
  ASensorEventQueue_enableSensor(q2, s);
  int r = 0;
  for (int i = 0; calls < 3 && i < 10; i++) r = ALooper_pollOnce(1000, NULL, NULL, NULL);
  check(calls == 3 && r == ALOOPER_POLL_CALLBACK, "events to a callback", "%d %d", calls, r);
  ASensorManager_destroyEventQueue(m, q2);
}

JNIEXPORT jstring JNICALL Java_nativelib_NdkTest_run(JNIEnv *env, jclass cls, jobject am, jobject surface) {
  jni(env, cls), assets(env, am), window(env, surface), looper();
  return (*env)->NewStringUTF(env, report);
}
