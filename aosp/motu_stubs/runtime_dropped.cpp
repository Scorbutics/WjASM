// motu wasm build: registrations of libandroid_runtime sources the browser build does not compile
// (input events, EventLog, StrictJarFile). HostRuntime registers only the classes the Java side
// names in `core_native_classes`; naming one of these makes registration succeed with no methods,
// so a call into one of them fails at the call (UnsatisfiedLinkError), never silently.
#include <jni.h>

namespace android {
int register_android_util_EventLog(JNIEnv*) { return 0; }
int register_android_view_KeyEvent(JNIEnv*) { return 0; }
int register_android_view_InputDevice(JNIEnv*) { return 0; }
int register_android_view_MotionEvent(JNIEnv*) { return 0; }
int register_android_view_KeyCharacterMap(JNIEnv*) { return 0; }
int register_android_view_VelocityTracker(JNIEnv*) { return 0; }
int register_android_util_jar_StrictJarFile(JNIEnv*) { return 0; }
}  // namespace android
