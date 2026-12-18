// motu: a JNIEnv and a JavaVM for native code compiled to wasm and run under CheerpJ.
//
// CheerpJ has no JNI for wasm modules, so this provides one. Every JNIEnv entry is a C function that
// calls the JS half (motu_jni.mjs) through EM_JS. What touches Java objects synchronously in JS (fields,
// arrays, strings, references) is a plain import; what has to run Java code (FindClass, method calls,
// constructors, exceptions) awaits, and the wasm stack is suspended by JSPI while CheerpJ runs it.
//
// References are integer handles into tables the JS half keeps (0 is null). A method or field ID is a C
// struct that keeps the signature, because the C side has to read a va_list in that signature's types.
// An entry this file does not implement aborts with its name, so a missing piece is never silent.

#include <emscripten.h>
#include <jni.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int id;          // index in the JS method table
    char ret;        // return type: one of VZBCSIJFDL
    char* params;    // one char per parameter, in order: ZBCSIJFDL
    int nparams;
} MotuMethod;

typedef struct {
    int id;
} MotuField;

// ------------------------------------------------------------------------------------------------ JS side

// Synchronous: what JS answers without running Java code (references, strings, exceptions).
EM_JS(int, mj_ref, (int op, int a, int b), { return Module.motuJni.ref(op, a, b); });
EM_JS(int, mj_string, (int op, int a, int b, int c, int d), { return Module.motuJni.string(op, a, b, c, d); });
EM_JS(int, mj_exception, (int op, int a), { return Module.motuJni.exception(op, a); });
EM_JS(void, mj_fatal, (const char* what), { Module.motuJni.fatal(what); });

// Asynchronous: these run Java code. Classes come from the caller's class loader (Robolectric's
// sandbox), members through reflection, so every class-level operation is a call into Java.
EM_ASYNC_JS(int, mj_method_id, (int cls, const char* name, const char* sig, int isStatic),
            { return await Module.motuJni.methodId(cls, name, sig, isStatic); });
EM_ASYNC_JS(int, mj_field_id, (int cls, const char* name, const char* sig, int isStatic),
            { return await Module.motuJni.fieldId(cls, name, sig, isStatic); });
EM_ASYNC_JS(int, mj_get_field_i, (int obj, int fid), { return await Module.motuJni.getField(obj, fid); });
EM_ASYNC_JS(int64_t, mj_get_field_j, (int obj, int fid), { return await Module.motuJni.getField(obj, fid); });
EM_ASYNC_JS(double, mj_get_field_d, (int obj, int fid), { return await Module.motuJni.getField(obj, fid); });
EM_ASYNC_JS(void, mj_set_field_i, (int obj, int fid, int v), { await Module.motuJni.setField(obj, fid, v); });
EM_ASYNC_JS(void, mj_set_field_j, (int obj, int fid, int64_t v), { await Module.motuJni.setField(obj, fid, v); });
EM_ASYNC_JS(void, mj_set_field_d, (int obj, int fid, double v), { await Module.motuJni.setField(obj, fid, v); });
EM_ASYNC_JS(int, mj_array, (int op, int a, int b, int c, int d),
            { return await Module.motuJni.array(op, a, b, c, d); });
EM_ASYNC_JS(int, mj_register, (int cls, const JNINativeMethod* methods, int n),
            { return await Module.motuJni.registerNatives(cls, methods, n); });
EM_ASYNC_JS(int, mj_find_class, (const char* name), { return await Module.motuJni.findClass(name); });
EM_ASYNC_JS(int, mj_call_i, (int kind, int target, int mid, const jvalue* args),
            { return await Module.motuJni.call(kind, target, mid, args); });
EM_ASYNC_JS(int64_t, mj_call_j, (int kind, int target, int mid, const jvalue* args),
            { return await Module.motuJni.call(kind, target, mid, args); });
EM_ASYNC_JS(double, mj_call_d, (int kind, int target, int mid, const jvalue* args),
            { return await Module.motuJni.call(kind, target, mid, args); });
EM_ASYNC_JS(int, mj_async_op, (int op, int a, int b), { return await Module.motuJni.asyncOp(op, a, b); });
EM_ASYNC_JS(int, mj_direct_address, (int buffer), { return await Module.motuJni.directAddress(buffer); });
EM_ASYNC_JS(int, mj_new_direct, (void* address, int capacity),
            { return await Module.motuJni.newDirect(address, capacity); });

// Operation codes shared with motu_jni.mjs.
enum { REF_NEW_LOCAL = 1, REF_NEW_GLOBAL, REF_NEW_WEAK, REF_DELETE, REF_SAME, REF_TYPE, REF_PUSH, REF_POP };
enum { STR_NEW_UTF = 1, STR_NEW_UTF16, STR_LENGTH, STR_UTF_LENGTH, STR_GET_UTF, STR_GET_UTF16, STR_RELEASE,
       STR_REGION, STR_UTF_REGION };
enum { ARR_LENGTH = 1, ARR_NEW, ARR_GET_ELEMENTS, ARR_RELEASE_ELEMENTS, ARR_GET_REGION, ARR_SET_REGION,
       ARR_NEW_OBJECT, ARR_GET_OBJECT, ARR_SET_OBJECT };
enum { EXC_THROW = 1, EXC_CHECK, EXC_OCCURRED, EXC_CLEAR, EXC_DESCRIBE };
enum { ASYNC_THROW_NEW = 1, ASYNC_OBJECT_CLASS, ASYNC_IS_INSTANCE, ASYNC_SUPERCLASS, ASYNC_ASSIGNABLE,
       ASYNC_ALLOC };
enum { CALL_VIRTUAL = 0, CALL_NONVIRTUAL = 1, CALL_STATIC = 2, CALL_NEW = 3 };

// --------------------------------------------------------------------------------------------- helpers

static void unimplemented(const char* what) {
    char buf[160];
    snprintf(buf, sizeof buf, "motu JNI: %s is not implemented", what);
    mj_fatal(buf);
    abort();
}

static char sig_char(const char** p) {
    char c = **p;
    if (c == 'L') {
        while (**p && **p != ';') (*p)++;
        (*p)++;
        return 'L';
    }
    if (c == '[') {
        while (**p == '[') (*p)++;
        if (**p == 'L') {
            while (**p && **p != ';') (*p)++;
        }
        (*p)++;
        return 'L';
    }
    (*p)++;
    return c;
}

static MotuMethod* make_method(int id, const char* sig) {
    MotuMethod* m = calloc(1, sizeof(MotuMethod));
    m->id = id;
    m->params = calloc(strlen(sig) + 1, 1);
    const char* p = sig + 1;  // after '('
    while (*p && *p != ')') m->params[m->nparams++] = sig_char(&p);
    p++;
    m->ret = sig_char(&p);
    return m;
}

// Read a va_list in a method's parameter types into a jvalue array (default promotions apply).
static void read_va(MotuMethod* m, va_list ap, jvalue* out) {
    for (int i = 0; i < m->nparams; i++) {
        switch (m->params[i]) {
            case 'Z': out[i].z = (jboolean)va_arg(ap, int); break;
            case 'B': out[i].b = (jbyte)va_arg(ap, int); break;
            case 'C': out[i].c = (jchar)va_arg(ap, int); break;
            case 'S': out[i].s = (jshort)va_arg(ap, int); break;
            case 'I': out[i].i = va_arg(ap, jint); break;
            case 'J': out[i].j = va_arg(ap, jlong); break;
            case 'F': out[i].f = (jfloat)va_arg(ap, double); break;
            case 'D': out[i].d = va_arg(ap, double); break;
            default: out[i].l = va_arg(ap, jobject); break;
        }
    }
}

#define H(x) ((int)(intptr_t)(x))
#define O(x) ((jobject)(intptr_t)(x))
#define MID(m) ((MotuMethod*)(m))

// -------------------------------------------------------------------------------------- class & method

static jint GetVersion(JNIEnv* env) { return JNI_VERSION_1_6; }
static jclass DefineClass(JNIEnv* env, const char* n, jobject l, const jbyte* b, jsize s) {
    unimplemented("DefineClass");
    return 0;
}
static jclass FindClass(JNIEnv* env, const char* name) { return (jclass)O(mj_find_class(name)); }
static jmethodID FromReflectedMethod(JNIEnv* env, jobject m) { unimplemented("FromReflectedMethod"); return 0; }
static jfieldID FromReflectedField(JNIEnv* env, jobject f) { unimplemented("FromReflectedField"); return 0; }
static jobject ToReflectedMethod(JNIEnv* env, jclass c, jmethodID m, jboolean s) {
    unimplemented("ToReflectedMethod");
    return 0;
}
static jclass GetSuperclass(JNIEnv* env, jclass c) { return (jclass)O(mj_async_op(ASYNC_SUPERCLASS, H(c), 0)); }
static jboolean IsAssignableFrom(JNIEnv* env, jclass a, jclass b) {
    return (jboolean)mj_async_op(ASYNC_ASSIGNABLE, H(a), H(b));
}
static jobject ToReflectedField(JNIEnv* env, jclass c, jfieldID f, jboolean s) {
    unimplemented("ToReflectedField");
    return 0;
}

static jmethodID method_id(jclass c, const char* name, const char* sig, int isStatic) {
    int id = mj_method_id(H(c), name, sig, isStatic);
    return id ? (jmethodID)make_method(id, sig) : 0;
}
static jmethodID GetMethodID(JNIEnv* env, jclass c, const char* n, const char* s) { return method_id(c, n, s, 0); }
static jmethodID GetStaticMethodID(JNIEnv* env, jclass c, const char* n, const char* s) {
    return method_id(c, n, s, 1);
}

// ------------------------------------------------------------------------------------------ exceptions

static jint Throw(JNIEnv* env, jthrowable t) { return mj_exception(EXC_THROW, H(t)); }
static jint ThrowNew(JNIEnv* env, jclass c, const char* msg) {
    return mj_async_op(ASYNC_THROW_NEW, H(c), H(msg));
}
static jthrowable ExceptionOccurred(JNIEnv* env) { return (jthrowable)O(mj_exception(EXC_OCCURRED, 0)); }
static void ExceptionDescribe(JNIEnv* env) { mj_exception(EXC_DESCRIBE, 0); }
static void ExceptionClear(JNIEnv* env) { mj_exception(EXC_CLEAR, 0); }
static jboolean ExceptionCheck(JNIEnv* env) { return (jboolean)mj_exception(EXC_CHECK, 0); }
static void FatalError(JNIEnv* env, const char* msg) {
    mj_fatal(msg);
    abort();
}

// ------------------------------------------------------------------------------------------ references

static jint PushLocalFrame(JNIEnv* env, jint n) { return mj_ref(REF_PUSH, 0, 0); }
static jobject PopLocalFrame(JNIEnv* env, jobject keep) { return O(mj_ref(REF_POP, H(keep), 0)); }
static jobject NewGlobalRef(JNIEnv* env, jobject o) { return O(mj_ref(REF_NEW_GLOBAL, H(o), 0)); }
static void DeleteGlobalRef(JNIEnv* env, jobject o) { mj_ref(REF_DELETE, H(o), 0); }
static void DeleteLocalRef(JNIEnv* env, jobject o) { mj_ref(REF_DELETE, H(o), 0); }
static jboolean IsSameObject(JNIEnv* env, jobject a, jobject b) { return (jboolean)mj_ref(REF_SAME, H(a), H(b)); }
static jobject NewLocalRef(JNIEnv* env, jobject o) { return O(mj_ref(REF_NEW_LOCAL, H(o), 0)); }
static jint EnsureLocalCapacity(JNIEnv* env, jint n) { return 0; }
static jweak NewWeakGlobalRef(JNIEnv* env, jobject o) { return (jweak)O(mj_ref(REF_NEW_WEAK, H(o), 0)); }
static void DeleteWeakGlobalRef(JNIEnv* env, jweak o) { mj_ref(REF_DELETE, H(o), 0); }
static jobjectRefType GetObjectRefType(JNIEnv* env, jobject o) { return (jobjectRefType)mj_ref(REF_TYPE, H(o), 0); }

// ------------------------------------------------------------------------------------- objects & calls

static jobject AllocObject(JNIEnv* env, jclass c) { return O(mj_async_op(ASYNC_ALLOC, H(c), 0)); }
static jobject NewObjectA(JNIEnv* env, jclass c, jmethodID m, const jvalue* a) {
    return O(mj_call_i(CALL_NEW, H(c), MID(m)->id, a));
}
static jobject NewObjectV(JNIEnv* env, jclass c, jmethodID m, va_list ap) {
    jvalue a[MID(m)->nparams + 1];
    read_va(MID(m), ap, a);
    return NewObjectA(env, c, m, a);
}
static jobject NewObject(JNIEnv* env, jclass c, jmethodID m, ...) {
    va_list ap;
    va_start(ap, m);
    jobject r = NewObjectV(env, c, m, ap);
    va_end(ap);
    return r;
}
static jclass GetObjectClass(JNIEnv* env, jobject o) { return (jclass)O(mj_async_op(ASYNC_OBJECT_CLASS, H(o), 0)); }
static jboolean IsInstanceOf(JNIEnv* env, jobject o, jclass c) {
    return (jboolean)mj_async_op(ASYNC_IS_INSTANCE, H(o), H(c));
}

// One family per return type: Call<T>Method / V / A, CallNonvirtual<T>Method / V / A, CallStatic<T>Method / V / A.
#define CALLS(Name, T, CALL, CONV)                                                                     \
    static T Call##Name##MethodA(JNIEnv* env, jobject o, jmethodID m, const jvalue* a) {               \
        return (T)CONV(CALL(CALL_VIRTUAL, H(o), MID(m)->id, a));                                       \
    }                                                                                                  \
    static T Call##Name##MethodV(JNIEnv* env, jobject o, jmethodID m, va_list ap) {                    \
        jvalue a[MID(m)->nparams + 1];                                                                 \
        read_va(MID(m), ap, a);                                                                        \
        return Call##Name##MethodA(env, o, m, a);                                                      \
    }                                                                                                  \
    static T Call##Name##Method(JNIEnv* env, jobject o, jmethodID m, ...) {                            \
        va_list ap;                                                                                    \
        va_start(ap, m);                                                                               \
        T r = Call##Name##MethodV(env, o, m, ap);                                                      \
        va_end(ap);                                                                                    \
        return r;                                                                                      \
    }                                                                                                  \
    static T CallNonvirtual##Name##MethodA(JNIEnv* env, jobject o, jclass c, jmethodID m,              \
                                           const jvalue* a) {                                          \
        return (T)CONV(CALL(CALL_NONVIRTUAL, H(o), MID(m)->id, a));                                    \
    }                                                                                                  \
    static T CallNonvirtual##Name##MethodV(JNIEnv* env, jobject o, jclass c, jmethodID m, va_list ap) { \
        jvalue a[MID(m)->nparams + 1];                                                                 \
        read_va(MID(m), ap, a);                                                                        \
        return CallNonvirtual##Name##MethodA(env, o, c, m, a);                                         \
    }                                                                                                  \
    static T CallNonvirtual##Name##Method(JNIEnv* env, jobject o, jclass c, jmethodID m, ...) {        \
        va_list ap;                                                                                    \
        va_start(ap, m);                                                                               \
        T r = CallNonvirtual##Name##MethodV(env, o, c, m, ap);                                         \
        va_end(ap);                                                                                    \
        return r;                                                                                      \
    }                                                                                                  \
    static T CallStatic##Name##MethodA(JNIEnv* env, jclass c, jmethodID m, const jvalue* a) {          \
        return (T)CONV(CALL(CALL_STATIC, H(c), MID(m)->id, a));                                        \
    }                                                                                                  \
    static T CallStatic##Name##MethodV(JNIEnv* env, jclass c, jmethodID m, va_list ap) {               \
        jvalue a[MID(m)->nparams + 1];                                                                 \
        read_va(MID(m), ap, a);                                                                        \
        return CallStatic##Name##MethodA(env, c, m, a);                                                \
    }                                                                                                  \
    static T CallStatic##Name##Method(JNIEnv* env, jclass c, jmethodID m, ...) {                       \
        va_list ap;                                                                                    \
        va_start(ap, m);                                                                               \
        T r = CallStatic##Name##MethodV(env, c, m, ap);                                                \
        va_end(ap);                                                                                    \
        return r;                                                                                      \
    }

#define AS_OBJ(x) ((jobject)(intptr_t)(x))
#define AS_IS(x) (x)
CALLS(Object, jobject, mj_call_i, AS_OBJ)
CALLS(Boolean, jboolean, mj_call_i, AS_IS)
CALLS(Byte, jbyte, mj_call_i, AS_IS)
CALLS(Char, jchar, mj_call_i, AS_IS)
CALLS(Short, jshort, mj_call_i, AS_IS)
CALLS(Int, jint, mj_call_i, AS_IS)
CALLS(Long, jlong, mj_call_j, AS_IS)
CALLS(Float, jfloat, mj_call_d, AS_IS)
CALLS(Double, jdouble, mj_call_d, AS_IS)

// void has no value to return
static void CallVoidMethodA(JNIEnv* env, jobject o, jmethodID m, const jvalue* a) {
    mj_call_i(CALL_VIRTUAL, H(o), MID(m)->id, a);
}
static void CallVoidMethodV(JNIEnv* env, jobject o, jmethodID m, va_list ap) {
    jvalue a[MID(m)->nparams + 1];
    read_va(MID(m), ap, a);
    CallVoidMethodA(env, o, m, a);
}
static void CallVoidMethod(JNIEnv* env, jobject o, jmethodID m, ...) {
    va_list ap;
    va_start(ap, m);
    CallVoidMethodV(env, o, m, ap);
    va_end(ap);
}
static void CallNonvirtualVoidMethodA(JNIEnv* env, jobject o, jclass c, jmethodID m, const jvalue* a) {
    mj_call_i(CALL_NONVIRTUAL, H(o), MID(m)->id, a);
}
static void CallNonvirtualVoidMethodV(JNIEnv* env, jobject o, jclass c, jmethodID m, va_list ap) {
    jvalue a[MID(m)->nparams + 1];
    read_va(MID(m), ap, a);
    CallNonvirtualVoidMethodA(env, o, c, m, a);
}
static void CallNonvirtualVoidMethod(JNIEnv* env, jobject o, jclass c, jmethodID m, ...) {
    va_list ap;
    va_start(ap, m);
    CallNonvirtualVoidMethodV(env, o, c, m, ap);
    va_end(ap);
}
static void CallStaticVoidMethodA(JNIEnv* env, jclass c, jmethodID m, const jvalue* a) {
    mj_call_i(CALL_STATIC, H(c), MID(m)->id, a);
}
static void CallStaticVoidMethodV(JNIEnv* env, jclass c, jmethodID m, va_list ap) {
    jvalue a[MID(m)->nparams + 1];
    read_va(MID(m), ap, a);
    CallStaticVoidMethodA(env, c, m, a);
}
static void CallStaticVoidMethod(JNIEnv* env, jclass c, jmethodID m, ...) {
    va_list ap;
    va_start(ap, m);
    CallStaticVoidMethodV(env, c, m, ap);
    va_end(ap);
}

// ---------------------------------------------------------------------------------------------- fields

static jfieldID field_id(jclass c, const char* name, const char* sig, int isStatic) {
    int id = mj_field_id(H(c), name, sig, isStatic);
    if (!id) return 0;
    MotuField* f = malloc(sizeof(MotuField));
    f->id = id;
    return (jfieldID)f;
}
static jfieldID GetFieldID(JNIEnv* env, jclass c, const char* n, const char* s) { return field_id(c, n, s, 0); }
static jfieldID GetStaticFieldID(JNIEnv* env, jclass c, const char* n, const char* s) {
    return field_id(c, n, s, 1);
}
#define FID(f) (((MotuField*)(f))->id)

#define FIELDS(Name, T, GET, SET, CONV)                                                       \
    static T Get##Name##Field(JNIEnv* env, jobject o, jfieldID f) {                           \
        return (T)CONV(GET(H(o), FID(f)));                                                    \
    }                                                                                         \
    static void Set##Name##Field(JNIEnv* env, jobject o, jfieldID f, T v) {                   \
        SET(H(o), FID(f), v);                                                                 \
    }                                                                                         \
    static T GetStatic##Name##Field(JNIEnv* env, jclass c, jfieldID f) {                      \
        return (T)CONV(GET(H(c), FID(f)));                                                    \
    }                                                                                         \
    static void SetStatic##Name##Field(JNIEnv* env, jclass c, jfieldID f, T v) {              \
        SET(H(c), FID(f), v);                                                                 \
    }

#define SET_OBJ(o, f, v) mj_set_field_i(o, f, H(v))
FIELDS(Object, jobject, mj_get_field_i, SET_OBJ, AS_OBJ)
FIELDS(Boolean, jboolean, mj_get_field_i, mj_set_field_i, AS_IS)
FIELDS(Byte, jbyte, mj_get_field_i, mj_set_field_i, AS_IS)
FIELDS(Char, jchar, mj_get_field_i, mj_set_field_i, AS_IS)
FIELDS(Short, jshort, mj_get_field_i, mj_set_field_i, AS_IS)
FIELDS(Int, jint, mj_get_field_i, mj_set_field_i, AS_IS)
FIELDS(Long, jlong, mj_get_field_j, mj_set_field_j, AS_IS)
FIELDS(Float, jfloat, mj_get_field_d, mj_set_field_d, AS_IS)
FIELDS(Double, jdouble, mj_get_field_d, mj_set_field_d, AS_IS)

// --------------------------------------------------------------------------------------------- strings

static jstring NewString(JNIEnv* env, const jchar* s, jsize n) { return (jstring)O(mj_string(STR_NEW_UTF16, H(s), n, 0, 0)); }
static jsize GetStringLength(JNIEnv* env, jstring s) { return mj_string(STR_LENGTH, H(s), 0, 0, 0); }
static const jchar* GetStringChars(JNIEnv* env, jstring s, jboolean* isCopy) {
    if (isCopy) *isCopy = JNI_TRUE;
    return (const jchar*)(intptr_t)mj_string(STR_GET_UTF16, H(s), 0, 0, 0);
}
static void ReleaseStringChars(JNIEnv* env, jstring s, const jchar* c) { free((void*)c); }
static jstring NewStringUTF(JNIEnv* env, const char* s) {
    return s ? (jstring)O(mj_string(STR_NEW_UTF, H(s), 0, 0, 0)) : 0;
}
static jsize GetStringUTFLength(JNIEnv* env, jstring s) { return mj_string(STR_UTF_LENGTH, H(s), 0, 0, 0); }
static const char* GetStringUTFChars(JNIEnv* env, jstring s, jboolean* isCopy) {
    if (isCopy) *isCopy = JNI_TRUE;
    return (const char*)(intptr_t)mj_string(STR_GET_UTF, H(s), 0, 0, 0);
}
static void ReleaseStringUTFChars(JNIEnv* env, jstring s, const char* c) { free((void*)c); }
static void GetStringRegion(JNIEnv* env, jstring s, jsize start, jsize len, jchar* buf) {
    mj_string(STR_REGION, H(s), start, len, H(buf));
}
static void GetStringUTFRegion(JNIEnv* env, jstring s, jsize start, jsize len, char* buf) {
    mj_string(STR_UTF_REGION, H(s), start, len, H(buf));
}
static const jchar* GetStringCritical(JNIEnv* env, jstring s, jboolean* isCopy) {
    return GetStringChars(env, s, isCopy);
}
static void ReleaseStringCritical(JNIEnv* env, jstring s, const jchar* c) { free((void*)c); }

// ---------------------------------------------------------------------------------------------- arrays

static jsize GetArrayLength(JNIEnv* env, jarray a) { return mj_array(ARR_LENGTH, H(a), 0, 0, 0); }
static jobjectArray NewObjectArray(JNIEnv* env, jsize n, jclass c, jobject init) {
    return (jobjectArray)O(mj_array(ARR_NEW_OBJECT, n, H(c), H(init), 0));
}
static jobject GetObjectArrayElement(JNIEnv* env, jobjectArray a, jsize i) {
    return O(mj_array(ARR_GET_OBJECT, H(a), i, 0, 0));
}
static void SetObjectArrayElement(JNIEnv* env, jobjectArray a, jsize i, jobject v) {
    mj_array(ARR_SET_OBJECT, H(a), i, H(v), 0);
}

#define ARRAYS(Name, T, K)                                                                          \
    static T##Array New##Name##Array(JNIEnv* env, jsize n) {                                        \
        return (T##Array)O(mj_array(ARR_NEW, K, n, 0, 0));                                          \
    }                                                                                               \
    static T* Get##Name##ArrayElements(JNIEnv* env, T##Array a, jboolean* isCopy) {                 \
        if (isCopy) *isCopy = JNI_TRUE;                                                             \
        return (T*)(intptr_t)mj_array(ARR_GET_ELEMENTS, H(a), 0, 0, 0);                             \
    }                                                                                               \
    static void Release##Name##ArrayElements(JNIEnv* env, T##Array a, T* e, jint mode) {            \
        mj_array(ARR_RELEASE_ELEMENTS, H(a), H(e), mode, 0);                                        \
    }                                                                                               \
    static void Get##Name##ArrayRegion(JNIEnv* env, T##Array a, jsize s, jsize n, T* buf) {         \
        mj_array(ARR_GET_REGION, H(a), s, n, H(buf));                                               \
    }                                                                                               \
    static void Set##Name##ArrayRegion(JNIEnv* env, T##Array a, jsize s, jsize n, const T* buf) {   \
        mj_array(ARR_SET_REGION, H(a), s, n, H(buf));                                               \
    }

ARRAYS(Boolean, jboolean, 'Z')
ARRAYS(Byte, jbyte, 'B')
ARRAYS(Char, jchar, 'C')
ARRAYS(Short, jshort, 'S')
ARRAYS(Int, jint, 'I')
ARRAYS(Long, jlong, 'J')
ARRAYS(Float, jfloat, 'F')
ARRAYS(Double, jdouble, 'D')

static void* GetPrimitiveArrayCritical(JNIEnv* env, jarray a, jboolean* isCopy) {
    if (isCopy) *isCopy = JNI_TRUE;
    return (void*)(intptr_t)mj_array(ARR_GET_ELEMENTS, H(a), 0, 0, 0);
}
static void ReleasePrimitiveArrayCritical(JNIEnv* env, jarray a, void* e, jint mode) {
    mj_array(ARR_RELEASE_ELEMENTS, H(a), H(e), mode, 0);
}

// ------------------------------------------------------------------------------------- natives & misc

static jint RegisterNatives(JNIEnv* env, jclass c, const JNINativeMethod* m, jint n) { return mj_register(H(c), m, n); }
static jint UnregisterNatives(JNIEnv* env, jclass c) { return 0; }
static jint MonitorEnter(JNIEnv* env, jobject o) { return 0; }  // one thread: nothing to exclude
static jint MonitorExit(JNIEnv* env, jobject o) { return 0; }

static JavaVM g_vm;
static jint GetJavaVM(JNIEnv* env, JavaVM** vm) {
    *vm = &g_vm;
    return 0;
}

static jobject NewDirectByteBuffer(JNIEnv* env, void* address, jlong capacity) {
    return O(mj_new_direct(address, (int)capacity));
}
static void* GetDirectBufferAddress(JNIEnv* env, jobject b) { return (void*)(intptr_t)mj_direct_address(H(b)); }
static jlong GetDirectBufferCapacity(JNIEnv* env, jobject b) {
    return mj_array(ARR_LENGTH, H(b), 1, 0, 0);  // b=1: the length of a buffer, not of an array
}

static const struct JNINativeInterface g_functions = {
#define F(x) .x = x,
    F(GetVersion) F(DefineClass) F(FindClass) F(FromReflectedMethod) F(FromReflectedField) F(ToReflectedMethod)
    F(GetSuperclass) F(IsAssignableFrom) F(ToReflectedField) F(Throw) F(ThrowNew) F(ExceptionOccurred)
    F(ExceptionDescribe) F(ExceptionClear) F(FatalError) F(PushLocalFrame) F(PopLocalFrame) F(NewGlobalRef)
    F(DeleteGlobalRef) F(DeleteLocalRef) F(IsSameObject) F(NewLocalRef) F(EnsureLocalCapacity) F(AllocObject)
    F(NewObject) F(NewObjectV) F(NewObjectA) F(GetObjectClass) F(IsInstanceOf) F(GetMethodID)
#define CALLF(N) F(Call##N##Method) F(Call##N##MethodV) F(Call##N##MethodA)
    CALLF(Object) CALLF(Boolean) CALLF(Byte) CALLF(Char) CALLF(Short) CALLF(Int) CALLF(Long) CALLF(Float)
    CALLF(Double) CALLF(Void)
#define NVF(N) F(CallNonvirtual##N##Method) F(CallNonvirtual##N##MethodV) F(CallNonvirtual##N##MethodA)
    NVF(Object) NVF(Boolean) NVF(Byte) NVF(Char) NVF(Short) NVF(Int) NVF(Long) NVF(Float) NVF(Double) NVF(Void)
    F(GetFieldID)
#define FLD(N) F(Get##N##Field)
    FLD(Object) FLD(Boolean) FLD(Byte) FLD(Char) FLD(Short) FLD(Int) FLD(Long) FLD(Float) FLD(Double)
#define SFLD(N) F(Set##N##Field)
    SFLD(Object) SFLD(Boolean) SFLD(Byte) SFLD(Char) SFLD(Short) SFLD(Int) SFLD(Long) SFLD(Float) SFLD(Double)
    F(GetStaticMethodID)
#define STF(N) F(CallStatic##N##Method) F(CallStatic##N##MethodV) F(CallStatic##N##MethodA)
    STF(Object) STF(Boolean) STF(Byte) STF(Char) STF(Short) STF(Int) STF(Long) STF(Float) STF(Double) STF(Void)
    F(GetStaticFieldID)
#define GSF(N) F(GetStatic##N##Field)
    GSF(Object) GSF(Boolean) GSF(Byte) GSF(Char) GSF(Short) GSF(Int) GSF(Long) GSF(Float) GSF(Double)
#define SSF(N) F(SetStatic##N##Field)
    SSF(Object) SSF(Boolean) SSF(Byte) SSF(Char) SSF(Short) SSF(Int) SSF(Long) SSF(Float) SSF(Double)
    F(NewString) F(GetStringLength) F(GetStringChars) F(ReleaseStringChars) F(NewStringUTF) F(GetStringUTFLength)
    F(GetStringUTFChars) F(ReleaseStringUTFChars) F(GetArrayLength) F(NewObjectArray) F(GetObjectArrayElement)
    F(SetObjectArrayElement)
#define ARRF(N) F(New##N##Array)
    ARRF(Boolean) ARRF(Byte) ARRF(Char) ARRF(Short) ARRF(Int) ARRF(Long) ARRF(Float) ARRF(Double)
#define ARRE(N) F(Get##N##ArrayElements)
    ARRE(Boolean) ARRE(Byte) ARRE(Char) ARRE(Short) ARRE(Int) ARRE(Long) ARRE(Float) ARRE(Double)
#define ARRR(N) F(Release##N##ArrayElements)
    ARRR(Boolean) ARRR(Byte) ARRR(Char) ARRR(Short) ARRR(Int) ARRR(Long) ARRR(Float) ARRR(Double)
#define ARRG(N) F(Get##N##ArrayRegion)
    ARRG(Boolean) ARRG(Byte) ARRG(Char) ARRG(Short) ARRG(Int) ARRG(Long) ARRG(Float) ARRG(Double)
#define ARRS(N) F(Set##N##ArrayRegion)
    ARRS(Boolean) ARRS(Byte) ARRS(Char) ARRS(Short) ARRS(Int) ARRS(Long) ARRS(Float) ARRS(Double)
    F(RegisterNatives) F(UnregisterNatives) F(MonitorEnter) F(MonitorExit) F(GetJavaVM) F(GetStringRegion)
    F(GetStringUTFRegion) F(GetPrimitiveArrayCritical) F(ReleasePrimitiveArrayCritical) F(GetStringCritical)
    F(ReleaseStringCritical) F(NewWeakGlobalRef) F(DeleteWeakGlobalRef) F(ExceptionCheck) F(NewDirectByteBuffer)
    F(GetDirectBufferAddress) F(GetDirectBufferCapacity) F(GetObjectRefType)
#undef F
};

static JNIEnv g_env = &g_functions;

static jint DestroyJavaVM(JavaVM* vm) { return 0; }
static jint AttachCurrentThread(JavaVM* vm, JNIEnv** env, void* args) {
    *env = &g_env;
    return 0;
}
static jint DetachCurrentThread(JavaVM* vm) { return 0; }
static jint GetEnv(JavaVM* vm, void** env, jint version) {
    *env = &g_env;
    return 0;
}
static const struct JNIInvokeInterface g_invoke = {
    .DestroyJavaVM = DestroyJavaVM,
    .AttachCurrentThread = AttachCurrentThread,
    .DetachCurrentThread = DetachCurrentThread,
    .GetEnv = GetEnv,
    .AttachCurrentThreadAsDaemon = AttachCurrentThread,
};
static JavaVM g_vm = &g_invoke;

EMSCRIPTEN_KEEPALIVE JNIEnv* motu_jni_env(void) { return &g_env; }
EMSCRIPTEN_KEEPALIVE JavaVM* motu_jni_vm(void) { return &g_vm; }

// JNI_OnLoad is the library's; this is how the JS half calls it (exported as a promising function).
extern jint JNI_OnLoad(JavaVM* vm, void* reserved);
EMSCRIPTEN_KEEPALIVE int motu_jni_onload(void) { return JNI_OnLoad(&g_vm, 0); }
