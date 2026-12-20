// libjnitest.so: native methods of every kind of signature (probes/nativelib/src/nativelib/JniTest.java).
#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int dep_ready(void);
int64_t dep_call(int64_t (*f)(int64_t), int64_t v);
static JavaVM *vm;
static __thread int calls;  // per thread

#define N(r, name, ...) JNIEXPORT r JNICALL Java_nativelib_JniTest_##name(JNIEnv *env, jclass c, ##__VA_ARGS__)
N(jboolean, not, jboolean v) { return !v; }
N(jbyte, neg8, jbyte v) { return -v; }
N(jshort, neg16, jshort v) { return -v; }
N(jchar, inc16, jchar v) { return v + 1; }
N(jint, neg32, jint v) { return -v; }
N(jlong, neg64, jlong v) { return -v; }
N(jfloat, half, jfloat v) { return v / 2; }
N(jdouble, halfd, jdouble v) { return v / 2; }
N(jobject, same, jobject v) { return v; }
N(void, count) { calls++; }
N(jint, counted) { return calls; }
// More arguments than registers, of both kinds, of all sizes.
N(jstring, many, jboolean z, jbyte b, jfloat f0, jshort s, jdouble d0, jchar ch, jint i, jlong j, jobject o, jfloat f1, jbyte b2,
  jdouble d1, jdouble d2, jfloat f2, jdouble d3, jdouble d4, jshort s2, jdouble d5, jfloat f3, jlong j2, jobject o2, jint i2) {
  char t[400];
  snprintf(t, sizeof t, "%d %d %g %d %g %d %d %lld %d %g %d %g %g %g %g %g %d %g %g %lld %d %d", z, b, f0, s, d0, ch, i, (long long) j,
           (*env)->GetStringUTFLength(env, o), f1, b2, d1, d2, f2, d3, d4, s2, d5, f3, (long long) j2, (*env)->GetStringUTFLength(env, o2), i2);
  return (*env)->NewStringUTF(env, t);
}
// From Java into C, the other library, C and Java again.
static __thread JNIEnv *cur;
static int64_t to_java(int64_t v) {
  jclass k = (*cur)->FindClass(cur, "nativelib/JniTest");
  return (*cur)->CallStaticLongMethod(cur, k, (*cur)->GetStaticMethodID(cur, k, "twice", "(J)J"), v);
}
N(jlong, round, jlong v) { return cur = env, dep_call(to_java, v); }
// A thread of the library's own that calls Java.
static void *thread(void *p) {
  (*vm)->AttachCurrentThread(vm, &cur, 0);
  *(jlong *) p = to_java(*(jlong *) p);
  (*vm)->DetachCurrentThread(vm);
  return 0;
}
static jlong registered_thread(JNIEnv *env, jobject self, jlong v) {
  pthread_t t;
  // Not the caller's class loader there: the class is looked up by the application's.
  pthread_create(&t, 0, thread, &v);
  pthread_join(t, 0);
  return v;
}
static jint registered_dep(JNIEnv *env, jobject self) { return dep_ready(); }
JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *v, void *reserved) {
  vm = v;
  JNIEnv *env;
  if ((*v)->GetEnv(v, (void **) &env, JNI_VERSION_1_6)) return -1;
  JNINativeMethod m[] = {{"onThread", "(J)J", (void *) registered_thread}, {"dep", "()I", (void *) registered_dep}};
  return (*env)->RegisterNatives(env, (*env)->FindClass(env, "nativelib/JniTest"), m, 2) ? -1 : JNI_VERSION_1_6;
}
