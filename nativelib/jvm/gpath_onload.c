// graphics-path (built from source, JNI_OnLoad renamed gpath_JNI_OnLoad) as a JVM library "gpath":
//   in java.wasm (static JDK), System.loadLibrary("gpath") finds JNI_OnLoad_gpath through the generated
//   dlsym table; on a desktop JDK (-DDESKTOP, a shared library) it finds JNI_OnLoad.
// The real name, "androidx.graphics.path", cannot be a C identifier: a static JDK needs the symbol
// JNI_OnLoad_androidx.graphics.path, which gen_dlfcn.py would have to declare with an asm label.
// Also: the probe's synthetic path (nativelib.GPathProbe.makePath), the same as harness.c's iter.
#include <jni.h>
#include <stdint.h>
#include <stdlib.h>

int harness_api_level = 30;  // read by compat/android/api-level.h: the synthetic path is PathRef30
jint gpath_JNI_OnLoad(JavaVM* vm, void* reserved);

#ifdef DESKTOP
JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void* reserved) { return gpath_JNI_OnLoad(vm, reserved); }
#else
// A built-in library must report JNI 1.8 or later (graphics-path reports 1.6).
__attribute__((visibility("default"))) jint JNI_OnLoad_gpath(JavaVM* vm, void* reserved) {
  jint v = gpath_JNI_OnLoad(vm, reserved);
  return v < 0 ? v : (v < JNI_VERSION_1_8 ? JNI_VERSION_1_8 : v);
}
#endif

static uint32_t lcg;
static float rnd(float lo, float hi) {
  lcg = lcg * 1664525u + 1013904223u;
  return lo + (hi - lo) * ((lcg >> 8) / 16777216.0f);
}
typedef struct {
  int32_t refCount;
  float l, t, r, b;
  float* points;
  int pointReserve, pointCount;
  uint8_t* verbs;
  int verbReserve, verbCount;
  float* conicWeights;
  int conicWeightsReserve, conicWeightsCount;
  uint32_t generationId;
} Ref30;
#define NVERBS 256

JNIEXPORT jlong JNICALL Java_nativelib_GPathProbe_makePath(JNIEnv* env, jclass c) {
  float* points = malloc(sizeof(float) * (NVERBS * 6 + 2));
  float* weights = malloc(sizeof(float) * NVERBS);
  uint8_t* verbs = malloc(NVERBS);
  Ref30* ref = malloc(sizeof(Ref30));
  void** skpath = malloc(sizeof(void*));
  lcg = 777;
  int np = 0, nw = 0;
  verbs[0] = 0;
  points[np++] = rnd(-500, 500), points[np++] = rnd(-500, 500);
  for (int i = 1; i < NVERBS; i++) {
    uint8_t v = 1 + (uint8_t)(rnd(0, 3.999f));
    verbs[i] = v;
    int k = v == 1 ? 1 : v == 4 ? 3 : 2;
    for (int j = 0; j < 2 * k; j++) points[np++] = rnd(-500, 500);
    if (v == 3) weights[nw++] = rnd(0.2f, 3.0f);
  }
  *ref = (Ref30){1, 0, 0, 0, 0, points, np / 2, np / 2, verbs, NVERBS, NVERBS, weights, nw, nw, 1};
  skpath[0] = ref;
  return (jlong)(intptr_t)skpath;
}
