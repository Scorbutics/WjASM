// The Java probe's synthetic path (nativelib.GPathProbe.makePath), in the arm64 layout a translated
// graphics-path reads (PathRef30 with 64-bit pointers). Linked beside an app's translated libraries:
//   nativelib/jvm/link.sh app DIR <this, compiled>
#include <jni.h>
#include <stdint.h>
#include <stdlib.h>

static uint32_t lcg;
static float rnd(float lo, float hi) {
  lcg = lcg * 1664525u + 1013904223u;
  return lo + (hi - lo) * ((lcg >> 8) / 16777216.0f);
}
typedef uint64_t lptr;  // an arm64 pointer
typedef struct {
  int32_t refCount;
  float l, t, r, b;
  lptr points;
  int pointReserve, pointCount;
  lptr verbs;
  int verbReserve, verbCount;
  lptr conicWeights;
  int conicWeightsReserve, conicWeightsCount;
  uint32_t generationId;
} Ref30;
#define NVERBS 256
#define LP(p) ((lptr)(uintptr_t)(p))

JNIEXPORT jlong JNICALL Java_nativelib_GPathProbe_makePath(JNIEnv* env, jclass c) {
  float* points = malloc(sizeof(float) * (NVERBS * 6 + 2));
  float* weights = malloc(sizeof(float) * NVERBS);
  uint8_t* verbs = malloc(NVERBS);
  Ref30* ref = malloc(sizeof(Ref30));
  lptr* skpath = malloc(sizeof(lptr));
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
  *ref = (Ref30){1, 0, 0, 0, 0, LP(points), np / 2, np / 2, LP(verbs), NVERBS, NVERBS, LP(weights), nw, nw, 1};
  skpath[0] = LP(ref);
  return (jlong)(intptr_t)skpath;
}
