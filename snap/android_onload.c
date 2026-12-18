// Robolectric's native runtime (AOSP's libandroid_runtime, hwui, Skia: build/aosp-native) linked into
// java.wasm. A static JDK treats a library as built in when JNI_OnLoad_<name> is in the program, so
// System.loadLibrary("android_runtime") lands here, and here calls the library's own JNI_OnLoad
// (frameworks/base/core/jni/platform/host/HostRuntime.cpp), which registers every native.
// The JDK refuses a built-in library that reports a JNI version below 1.8.
typedef struct JavaVM_ JavaVM;
extern int JNI_OnLoad(JavaVM* vm, void* reserved);

#define JNI_VERSION_1_8 0x00010008

__attribute__((visibility("default"))) int JNI_OnLoad_android_runtime(JavaVM* vm, void* reserved) {
  int v = JNI_OnLoad(vm, reserved);
  return v < 0 ? v : (v < JNI_VERSION_1_8 ? JNI_VERSION_1_8 : v);
}
