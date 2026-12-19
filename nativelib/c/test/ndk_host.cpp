// The translated ndktest.c inside this machine's own JVM: the library System.load gives to it.
#include "ecv.h"
extern "C" {
ECV_DESC(ndktest);
}
static ecv_lib *lib;
extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *) { return lib = ecv_load(&ndktest_desc), ecv_onload(lib, vm); }
extern "C" JNIEXPORT jstring JNICALL Java_nativelib_NdkTest_run(JNIEnv *env, jclass c, jobject am, jobject surface) {
  uint64_t x[4] = {ecv_guest_env(env), (uint64_t) (uintptr_t) c, (uint64_t) (uintptr_t) am, (uint64_t) (uintptr_t) surface};
  return (jstring) (uintptr_t) ecv_call(lib, ecv_sym(lib, "Java_nativelib_NdkTest_run"), x, 4, nullptr, 0, nullptr);
}
