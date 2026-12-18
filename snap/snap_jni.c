// Java's way in: class Snap { static native int take(); static native int generation(); }
// A static JDK treats a library as built in when JNI_OnLoad_<name> is
// linked, so System.loadLibrary("snap") finds these in java.wasm itself.
// The shims build without the JDK's headers: the few JNI types needed.
#include "snap.h"

#define JNIEXPORT __attribute__((visibility("default"))) __attribute__((used))
#define JNICALL
#define JNI_VERSION_1_8 0x00010008
typedef int jint;
typedef void JavaVM;
typedef void JNIEnv;
typedef void* jclass;

JNIEXPORT jint JNICALL JNI_OnLoad_snap(JavaVM* vm, void* reserved) {
  (void)vm; (void)reserved;
  return JNI_VERSION_1_8;
}

JNIEXPORT jint JNICALL Java_Snap_take(JNIEnv* env, jclass cls) {
  (void)env; (void)cls;
  return snap_take();
}

JNIEXPORT jint JNICALL Java_Snap_generation(JNIEnv* env, jclass cls) {
  (void)env; (void)cls;
  return snap_generation();
}
