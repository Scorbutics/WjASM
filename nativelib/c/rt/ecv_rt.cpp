// Option C runtime: loads arm64 libraries translated by nativelib/c/lift.sh into this process's memory and
// runs them. Guest address == host address: the image is mapped at a run-time base (the lifted code was
// rebiased to it), guest pointers to host data (malloc, JNI arrays) are used as they are.
//
// Guest -> host calls (imports, JNI functions) go through thunks: 64-bit tags in [THUNK, THUNK + 4n) that
// __remill_function_call / __remill_jump recognise. A thunk unpacks a C function's parameters from the
// guest registers following AAPCS64 and writes its result back (call_host below).
//
// Build: -I<elfconv>/backend/remill/include [-DECV_EXTENSIONS=\"list.h\"]
#ifdef __wasm__
#include <emscripten/console.h>
#include <emscripten/stack.h>
#endif

#include "ecv.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <malloc.h>
#include <map>
#include <mutex>
#include <new>
#include <pthread.h>
#include <setjmp.h>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "remill/Arch/AArch64/Runtime/State.h"

static_assert(sizeof(State) == 1280, "State layout differs from the lifted code's");

// The NDK's jni.h (the harness) and OpenJDK's (java.wasm) name the function tables differently.
#ifdef _JAVASOFT_JNI_H_
typedef JNINativeInterface_ EnvFns;
typedef JNIInvokeInterface_ VmFns;
typedef void **AttachOut;
#else
typedef JNINativeInterface EnvFns;
typedef JNIInvokeInterface VmFns;
typedef JNIEnv **AttachOut;
#endif

typedef void (*EcvFunc)(uint8_t *, State *, uint64_t, ecv_lib *);

static const uint64_t THUNK = 0x7e5800000000ULL;

struct ecv_lib {
  const ecv_desc *d;
  uint8_t *mem;
  uint64_t base, link, span, bias;  // host = link + bias
  std::vector<std::pair<uint64_t, EcvFunc>> funcs;  // link addresses, sorted
  std::map<uint64_t, std::unordered_map<uint64_t, void *>> blocks;  // fn -> bb -> block address
  std::unordered_map<std::string, uint64_t> exports;  // defined dynamic symbols, at their host address
  std::vector<uint8_t> phdrs;  // the program headers, relative to base (dl_iterate_phdr)
  uint64_t tls_image = 0, tls_filesz = 0, tls_memsz = 0, tls_align = 1;  // PT_TLS
};
// Never destroyed: at exit a library's threads may still run, and need the runtime as they need libc on Android.
#define LASTING [[clang::no_destroy]]
LASTING static std::vector<ecv_lib *> libs;  // in load order

// What the runtime and Android's log say goes to the console, not to stderr: a library may have redirected descriptor 2
// to itself, and would be given what it logs to log again, without end. level: Android's, 2 to 7.
static void say_line(int level, const char *text) {
#ifdef __EMSCRIPTEN__
  if (level >= 6) emscripten_console_error(text);
  else if (level == 5) emscripten_console_warn(text);
  else emscripten_console_log(text);
#else
  (void) level;
  fprintf(stderr, "%s\n", text);
#endif
}
static void say_v(int level, const char *fmt, va_list ap) {
  char text[1024] = "ecv: ";
  vsnprintf(text + 5, sizeof(text) - 5, fmt, ap);
  say_line(level, text);
}
static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  say_v(5, fmt, ap);
  va_end(ap);
}
[[noreturn]] static void die(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void die(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  say_v(6, fmt, ap);
  va_end(ap);
  abort();
}

// The host's C stack is not the guest's: it must not run out unnoticed (a coroutine's is small).
static inline void check_host_stack() {
#ifdef __wasm__
  if (__builtin_expect(emscripten_stack_get_free() < 8192, 0)) die("the host's C stack is full");
#endif
}

// ---- threads: one State and one guest stack per host thread ----

// A translated function that can be resumed in its middle (ecv_guard), or a call from the host that
// nothing may unwind past.
struct Guard {
  Guard *prev;
  uint64_t sp;  // the guest SP at its entry: the frames it called are below
  bool host;
#ifndef __wasm__
  jmp_buf env;
#endif
};

struct Context;  // a parked stack (fibers.inc)
struct Thread {
  State st;
  uint8_t *stack;
  uint64_t stack_size;
  uint64_t tls[64];  // bionic TLS slots; TLS_SLOT_STACK_GUARD (5) is the stack protector canary
  Guard *guards;     // the innermost one
  uint64_t resume_pc;
  int err;           // the guest's errno, with the guest's values
  struct {
    uint64_t value;
    uint32_t gen;
  } specific[128];  // pthread_setspecific
  std::atomic<uint64_t> pending;  // signals sent and not yet handled, and those blocked (bionic_posix.inc)
  uint64_t sigmask;
  char name[16];                  // prctl(PR_SET_NAME)
  std::string dl_error, dl_shown;
  std::unordered_map<ecv_lib *, void *> tls_blocks;  // each library's thread_local variables, made on first use
  std::vector<Context *> contexts;  // its stacks, if it has changed stack, and the one it is on
  Context *context;
};
static void run_key_destructors(Thread *);
static void drop_context(Context *);
static void drop_contexts(Thread *, uint64_t from, uint64_t to);
static thread_local Thread *self;
LASTING static std::map<pthread_t, Thread *> threads;  // those that have run guest code
LASTING static std::mutex threads_lock;
static void thread_exit(void *p) {
  self = (Thread *) p;  // the destructors are guest code: they need this State
  run_key_destructors(self);
  {
    std::lock_guard<std::mutex> g(threads_lock);
    threads.erase(pthread_self());
  }
  for (auto &b : self->tls_blocks) free(b.second);
  for (Context *c : self->contexts)
    if (c != self->context) drop_context(c);
  free(self->stack);
  self->~Thread();
  operator delete(self, std::align_val_t(16));
  self = nullptr;
}
static Thread *new_thread(size_t stack_size = 0) {
  static pthread_key_t key;
  static std::once_flag once;
  std::call_once(once, [] { pthread_key_create(&key, thread_exit); });
  self = new (std::align_val_t(16)) Thread();
  memset(&self->st, 0, sizeof(State));
  const size_t size = std::max<size_t>(1 << 20, (stack_size + 15) & ~(size_t) 15);
  self->stack = (uint8_t *) aligned_alloc(16, size);
  if (!self->stack) die("no memory for a guest stack of %zu bytes", size);
  self->stack_size = size;
  self->st.gpr.sp.qword = (uint64_t) (uintptr_t) (self->stack + size);
  self->tls[5] = 0x5eed5eed5eed5eedULL;
  self->st.sr.tpidr_el0.qword = (uint64_t) (uintptr_t) self->tls;
  pthread_setspecific(key, self);
  std::lock_guard<std::mutex> g(threads_lock);
  threads[pthread_self()] = self;
  return self;
}
static inline Thread *thread() { return self ? self : new_thread(); }

// ---- thunks ----

typedef void (*Thunk)(State *);
LASTING static std::vector<std::pair<std::string, Thunk>> thunks;
LASTING static std::unordered_map<std::string, uint64_t> thunk_by_name;
LASTING static std::mutex thunk_lock;

static uint64_t add_thunk(const std::string &name, Thunk t) {
  std::lock_guard<std::mutex> g(thunk_lock);
  auto it = thunk_by_name.find(name);
  if (it != thunk_by_name.end()) return it->second;
  uint64_t tag = THUNK + 4 * thunks.size();
  thunks.push_back({name, t});
  thunk_by_name[name] = tag;
  return tag;
}

// A guest JNIEnv / JavaVM: the function table pointer, then the host object it stands for.
struct GuestObj {
  uint64_t functions;
  uint64_t host;
};

// Data imports (__sF, stdin, ...): name -> address.
LASTING static std::unordered_map<std::string, uint64_t> data_syms;
static FILE *host_file(uint64_t f);
struct Fd {  // a descriptor the guest names: 0, 1 and 2 are its own (bionic_libc.inc)
  int n;
  operator int() const { return n; }
};
static int host_fd(int fd);
#ifdef ECV_JVM
// No snapshot while a thread is in a module, whose code Asyncify did not see: above 0, the thread does not park (snap.c).
extern "C" __thread int snap_js_ffi_depth;
#endif
static uint64_t find_symbol(const std::string &name);
static ecv_lib *lib_of(uint64_t addr);

static uint64_t call_guest(ecv_lib *l, uint64_t addr, const uint64_t *x, int nx, const uint64_t *v, int nv,
                           uint64_t *v0, uint64_t x30, const uint64_t *stack = nullptr, int ns = 0);

// Calls guest code (a callback given to the host) with integer arguments. Its return address is the
// guest's call of the host function: to the guest's unwinder, that call made this one.
template <typename... A>
static uint64_t guest_call(uint64_t fn, A... a) {
  uint64_t x[sizeof...(A) + 1] = {(uint64_t) a...};
  return call_guest(lib_of(fn), fn, x, sizeof...(A), nullptr, 0, nullptr, thread()->st.gpr.x30.qword);
}

// The guest's long double is IEEE binary128, like wasm32's; x86_64's is converted.
#if __LDBL_MANT_DIG__ == 113
typedef long double Binary128;
#else
typedef __float128 Binary128;
#endif
static long double ld_from_guest(const void *p) {
  Binary128 b;
  memcpy(&b, p, 16);
  return (long double) b;
}
static void ld_to_guest(void *p, long double d) {
  Binary128 b = d;
  memcpy(p, &b, 16);
}

struct Unpack {
  State *st;
  int x = 0, v = 0;
  uint64_t stack = 0;  // bytes of stack arguments taken (AAPCS64: 8-byte slots)
  template <typename T>
  T get() {
    if constexpr (std::is_same_v<T, JNIEnv *> || std::is_same_v<T, JavaVM *>) {
      auto *g = (GuestObj *) (uintptr_t) next_x();
      return (T) (uintptr_t) g->host;
    } else if constexpr (std::is_same_v<T, FILE *>) {
      return host_file(next_x());
    } else if constexpr (std::is_same_v<T, Fd>) {
      return Fd{host_fd((int) next_x())};
    } else if constexpr (std::is_pointer_v<T>) {
      return (T) (uintptr_t) next_x();
    } else if constexpr (std::is_same_v<T, long double>) {
      if (v < 8) return ld_from_guest(&st->simd.v[v++]);
      stack = (stack + 15) & ~15ULL;
      return ld_from_guest(slot(16));
    } else if constexpr (std::is_floating_point_v<T>) {
      T f;
      memcpy(&f, v < 8 ? (void *) &st->simd.v[v++] : slot(8), sizeof(T));
      return f;
    } else {
      static_assert(std::is_integral_v<T>);
      return (T) next_x();
    }
  }
  void *slot(int size) {
    auto *p = (void *) (uintptr_t) (st->gpr.sp.qword + stack);
    stack += size;
    return p;
  }
  uint64_t next_x() { return x < 8 ? reg(x++) : *(uint64_t *) slot(8); }
  uint64_t reg(int i) {
    // GPR is {pad, x0, pad, x1, ...}: 16 bytes per register.
    return ((Reg *) ((uint8_t *) &st->gpr.x0 + 16 * i))->qword;
  }
};

template <typename R>
static void put(State *st, R r) {
  if constexpr (std::is_same_v<R, float>) {
    st->simd.v[0] = 0;
    memcpy(&st->simd.v[0], &r, 4);
  } else if constexpr (std::is_same_v<R, double>) {
    st->simd.v[0] = 0;
    memcpy(&st->simd.v[0], &r, 8);
  } else if constexpr (std::is_same_v<R, long double>) {
    ld_to_guest(&st->simd.v[0], r);
  } else if constexpr (std::is_pointer_v<R>) {
    st->gpr.x0.qword = (uint64_t) (uintptr_t) r;
  } else if constexpr (std::is_signed_v<R>) {
    st->gpr.x0.qword = (uint64_t) (int64_t) r;
  } else {
    st->gpr.x0.qword = (uint64_t) r;
  }
}

template <typename R, typename... A>
static void call_host(State *st, R (*fn)(A...)) {
  Unpack u{st};
  std::tuple<A...> args{u.template get<A>()...};  // braced init: evaluated left to right
  if constexpr (std::is_void_v<R>) std::apply(fn, args);
  else put<R>(st, std::apply(fn, args));
}

// ---- libc imports ----

// The libraries whose functions the runtime answers, which dlopen opens without a file. An extension adds its own.
static std::vector<std::string> &own_libraries() {
  static std::vector<std::string> all{"liblog.so", "libc.so", "libm.so", "libdl.so"};
  return all;
}

#include "bionic_libc.inc"
#include "ecv_interp.inc"
#ifdef ECV_GLES
#include "gles.inc"
#endif

// Extensions: more of a platform's libraries for translated code, kept outside this runtime. -DECV_EXTENSIONS="list.h", a
// file that includes each one. An extension answers imports with LIBC() and the like from its init function, and may be
// told of each library's JNI_OnLoad: ECV_EXTENSION(name, init, onload), either function may be null. Its init names the
// libraries it stands for in own_libraries(), for dlopen.
struct EcvExtension {
  void (*init)();
  void (*onload)(JavaVM *);
};
static std::vector<EcvExtension> &extensions() {
  static std::vector<EcvExtension> all;
  return all;
}
static bool add_extension(void (*init)(), void (*onload)(JavaVM *)) {
  extensions().push_back({init, onload});
  return true;
}
#define ECV_EXTENSION(name, init, onload) static const bool ecv_extension_##name = add_extension(init, onload)
#ifdef ECV_EXTENSIONS
#include ECV_EXTENSIONS
#endif

// ---- JNI ----

// One 8-byte guest entry per host function pointer (4 bytes on wasm32).
static uint64_t env_table[sizeof(EnvFns) / sizeof(void *)];
static uint64_t vm_table[sizeof(VmFns) / sizeof(void *)];

static GuestObj *guest_obj(void *host, uint64_t *table) {
  LASTING static std::mutex m;
  LASTING static std::unordered_map<void *, GuestObj *> objs;
  std::lock_guard<std::mutex> g(m);
  auto &o = objs[host];
  if (!o) o = new GuestObj{(uint64_t) (uintptr_t) table, (uint64_t) (uintptr_t) host};
  return o;
}
uint64_t ecv_guest_env(JNIEnv *env) {
  static thread_local JNIEnv *last;
  static thread_local uint64_t last_g;
  if (env != last) last = env, last_g = (uint64_t) (uintptr_t) guest_obj(env, env_table);
  return last_g;
}
uint64_t ecv_guest_vm(JavaVM *vm) { return (uint64_t) (uintptr_t) guest_obj(vm, vm_table); }


// RegisterNatives: the guest's JNINativeMethod is {char *name, char *signature, void *fnPtr}, 8 bytes each.
static jint g_RegisterNatives(JNIEnv *env, jclass c, const uint64_t *m, jint n) {
  std::vector<JNINativeMethod> host(n);
  for (jint i = 0; i < n; i++) {
    const char *name = (const char *) (uintptr_t) m[3 * i], *sig = (const char *) (uintptr_t) m[3 * i + 1];
    uint64_t fn = m[3 * i + 2];
#ifdef ECV_JVM
    void *br = (void *) (uintptr_t) fn;  // __wrap_ffi_call knows it (jvm.inc)
#else
    void *br = nullptr;
#endif
    if (!br) die("RegisterNatives %s%s: only in a JVM built with the loader (ECV_JVM), whose ffi_call passes the arguments", name, sig);
    host[i] = {(char *) name, (char *) sig, br};
  }
  return env->functions->RegisterNatives(env, c, host.data(), n);
}
static jint g_GetEnv(JavaVM *vm, uint64_t *out, jint version) {
  JNIEnv *env = nullptr;
  jint r = vm->functions->GetEnv(vm, (void **) &env, version);
  *out = r == JNI_OK ? ecv_guest_env(env) : 0;
  return r;
}
struct GuestAttachArgs {
  jint version;
  uint64_t name, group;
};
static jint attach_thread(JavaVM *vm, uint64_t *out, const GuestAttachArgs *g, bool daemon) {
  JNIEnv *env = nullptr;
  JavaVMAttachArgs args = {};
  if (g) args.version = g->version, args.name = (char *) (uintptr_t) g->name, args.group = (jobject) (uintptr_t) g->group;
  auto f = daemon ? vm->functions->AttachCurrentThreadAsDaemon : vm->functions->AttachCurrentThread;
  jint r = f(vm, (AttachOut) &env, g ? &args : nullptr);
  *out = r == JNI_OK ? ecv_guest_env(env) : 0;
  return r;
}
static jint g_AttachCurrentThread(JavaVM *vm, uint64_t *out, const GuestAttachArgs *g) { return attach_thread(vm, out, g, false); }
static jint g_AttachCurrentThreadAsDaemon(JavaVM *vm, uint64_t *out, const GuestAttachArgs *g) { return attach_thread(vm, out, g, true); }
static jint g_GetJavaVM(JNIEnv *env, uint64_t *out) {
  JavaVM *vm = nullptr;
  jint r = env->GetJavaVM(&vm);
  *out = r == JNI_OK ? ecv_guest_vm(vm) : 0;
  return r;
}

// A method's argument types, by its ID: what a variadic call of it has to read.
LASTING static std::unordered_map<jmethodID, std::string> method_args;
LASTING static std::mutex method_lock;
static jmethodID known_method(jmethodID m, const char *sig) {
  if (!m) return m;
  std::string args;
  for (const char *p = sig + 1; *p && *p != ')'; p++) {
    bool array = *p == '[';
    while (*p == '[') p++;
    args += array || *p == 'L' ? 'L' : *p;
    if (*p == 'L') p = strchr(p, ';');
  }
  std::lock_guard<std::mutex> g(method_lock);
  method_args[m] = args;
  return m;
}
static jmethodID g_GetMethodID(JNIEnv *env, jclass c, const char *name, const char *sig) { return known_method(env->GetMethodID(c, name, sig), sig); }
static jmethodID g_GetStaticMethodID(JNIEnv *env, jclass c, const char *name, const char *sig) {
  return known_method(env->GetStaticMethodID(c, name, sig), sig);
}
static std::vector<jvalue> method_values(jmethodID m, VarArgs &va) {
  std::string args;
  {
    std::lock_guard<std::mutex> g(method_lock);
    auto it = method_args.find(m);
    if (it == method_args.end()) die("JNI: a call of a method whose ID did not come from GetMethodID: not supported");
    args = it->second;
  }
  std::vector<jvalue> v(args.size() + 1);
  for (size_t i = 0; i < args.size(); i++) {
    v[i].j = 0;
    switch (args[i]) {
      case 'F': v[i].f = (jfloat) va.next_double(); break;
      case 'D': v[i].d = va.next_double(); break;
      case 'L': v[i].l = (jobject) (uintptr_t) va.next_int(); break;
      case 'Z': v[i].z = (jboolean) va.next_int(); break;
      case 'B': v[i].b = (jbyte) va.next_int(); break;
      case 'C': v[i].c = (jchar) va.next_int(); break;
      case 'S': v[i].s = (jshort) va.next_int(); break;
      case 'I': v[i].i = (jint) va.next_int(); break;
      default: v[i].j = (jlong) va.next_int();
    }
  }
  return v;
}
// fn(env, object or class, [class,] method, jvalue *) for a guest call with the arguments themselves.
template <bool NONVIRTUAL, bool LIST, typename F>
static void call_method(State *st, F fn) {
  Unpack u{st};
  auto *env = u.get<JNIEnv *>();
  auto on = u.get<jobject>();
  jclass c = nullptr;
  if constexpr (NONVIRTUAL) c = u.get<jclass>();
  auto m = u.get<jmethodID>();
  VarArgs va = LIST ? VarArgs(u.next_x()) : VarArgs(u);
  std::vector<jvalue> v = method_values(m, va);
  auto call = [&] {
    if constexpr (NONVIRTUAL) return fn(env, on, c, m, v.data());
    else return fn(env, (std::conditional_t<std::is_invocable_v<F, JNIEnv *, jclass, jmethodID, const jvalue *>, jclass, jobject>) on, m, v.data());
  };
  if constexpr (std::is_void_v<decltype(call())>) call();
  else put(st, call());
}
#define CALL_FN(F, A, NONVIRTUAL, LIST) \
  env_table[offsetof(EnvFns, F) / sizeof(void *)] = add_thunk("JNI." #F, [](State *st) { \
    call_method<NONVIRTUAL, LIST>(st, ((JNIEnv *) (uintptr_t) ((GuestObj *) (uintptr_t) st->gpr.x0.qword)->host)->functions->A); \
  });
#define ENV_FN(F, ...) env_table[offsetof(EnvFns, F) / sizeof(void *)] = add_thunk("JNI." #F, [](State *st) { call_host(st, __VA_ARGS__); })
#define VM_FN(F, ...) vm_table[offsetof(VmFns, F) / sizeof(void *)] = add_thunk("JavaVM." #F, [](State *st) { call_host(st, __VA_ARGS__); })

// A thunk that calls the host JNIEnv's own function F with the guest's arguments.
#define JNI_FN(F) \
  env_table[offsetof(EnvFns, F) / sizeof(void *)] = add_thunk("JNI." #F, [](State *st) { \
    auto *env = (JNIEnv *) (uintptr_t) ((GuestObj *) (uintptr_t) st->gpr.x0.qword)->host; \
    call_host(st, env->functions->F); \
  })

static void init_jni() {
  for (size_t i = 0; i < sizeof(env_table) / sizeof(env_table[0]); i++) {
    env_table[i] = add_thunk("JNI#" + std::to_string(i), [](State *st) {
      die("JNIEnv function #%lu is not bridged", (unsigned long) ((st->gpr.pc.qword - THUNK) / 4));
    });
  }
  for (size_t i = 0; i < sizeof(vm_table) / sizeof(vm_table[0]); i++)
    vm_table[i] = add_thunk("JavaVM#" + std::to_string(i), [](State *) { die("a JavaVM function is not bridged"); });
  vm_table[offsetof(VmFns, GetEnv) / sizeof(void *)] = add_thunk("JavaVM.GetEnv", [](State *st) {
    call_host(st, g_GetEnv);
  });
  vm_table[offsetof(VmFns, AttachCurrentThread) / sizeof(void *)] =
      add_thunk("JavaVM.AttachCurrentThread", [](State *st) { call_host(st, g_AttachCurrentThread); });
  env_table[offsetof(EnvFns, RegisterNatives) / sizeof(void *)] =
      add_thunk("JNI.RegisterNatives", [](State *st) { call_host(st, g_RegisterNatives); });
  // Every function whose arguments pass as they are (a jvalue is the same 8 bytes on both sides).
  JNI_FN(GetVersion); JNI_FN(DefineClass); JNI_FN(FindClass); JNI_FN(FromReflectedMethod); JNI_FN(FromReflectedField);
  JNI_FN(ToReflectedMethod); JNI_FN(GetSuperclass); JNI_FN(IsAssignableFrom); JNI_FN(ToReflectedField); JNI_FN(Throw);
  JNI_FN(ThrowNew); JNI_FN(ExceptionOccurred); JNI_FN(ExceptionDescribe); JNI_FN(ExceptionClear); JNI_FN(FatalError);
  JNI_FN(PushLocalFrame); JNI_FN(PopLocalFrame); JNI_FN(NewGlobalRef); JNI_FN(DeleteGlobalRef);
  JNI_FN(DeleteLocalRef); JNI_FN(IsSameObject); JNI_FN(NewLocalRef); JNI_FN(EnsureLocalCapacity); JNI_FN(AllocObject);
  JNI_FN(NewObjectA); JNI_FN(GetObjectClass); JNI_FN(IsInstanceOf); JNI_FN(CallObjectMethodA);
  JNI_FN(CallBooleanMethodA); JNI_FN(CallByteMethodA); JNI_FN(CallCharMethodA); JNI_FN(CallShortMethodA);
  JNI_FN(CallIntMethodA); JNI_FN(CallLongMethodA); JNI_FN(CallFloatMethodA); JNI_FN(CallDoubleMethodA);
  JNI_FN(CallVoidMethodA); JNI_FN(CallNonvirtualObjectMethodA); JNI_FN(CallNonvirtualBooleanMethodA);
  JNI_FN(CallNonvirtualByteMethodA); JNI_FN(CallNonvirtualCharMethodA); JNI_FN(CallNonvirtualShortMethodA);
  JNI_FN(CallNonvirtualIntMethodA); JNI_FN(CallNonvirtualLongMethodA); JNI_FN(CallNonvirtualFloatMethodA);
  JNI_FN(CallNonvirtualDoubleMethodA); JNI_FN(CallNonvirtualVoidMethodA); JNI_FN(GetFieldID); JNI_FN(GetObjectField);
  JNI_FN(GetBooleanField); JNI_FN(GetByteField); JNI_FN(GetCharField); JNI_FN(GetShortField); JNI_FN(GetIntField);
  JNI_FN(GetLongField); JNI_FN(GetFloatField); JNI_FN(GetDoubleField); JNI_FN(SetObjectField);
  JNI_FN(SetBooleanField); JNI_FN(SetByteField); JNI_FN(SetCharField); JNI_FN(SetShortField); JNI_FN(SetIntField);
  JNI_FN(SetLongField); JNI_FN(SetFloatField); JNI_FN(SetDoubleField); JNI_FN(CallStaticObjectMethodA);
  JNI_FN(CallStaticBooleanMethodA); JNI_FN(CallStaticByteMethodA); JNI_FN(CallStaticCharMethodA);
  JNI_FN(CallStaticShortMethodA); JNI_FN(CallStaticIntMethodA); JNI_FN(CallStaticLongMethodA);
  JNI_FN(CallStaticFloatMethodA); JNI_FN(CallStaticDoubleMethodA); JNI_FN(CallStaticVoidMethodA);
  JNI_FN(GetStaticFieldID); JNI_FN(GetStaticObjectField); JNI_FN(GetStaticBooleanField); JNI_FN(GetStaticByteField);
  JNI_FN(GetStaticCharField); JNI_FN(GetStaticShortField); JNI_FN(GetStaticIntField); JNI_FN(GetStaticLongField);
  JNI_FN(GetStaticFloatField); JNI_FN(GetStaticDoubleField); JNI_FN(SetStaticObjectField);
  JNI_FN(SetStaticBooleanField); JNI_FN(SetStaticByteField); JNI_FN(SetStaticCharField); JNI_FN(SetStaticShortField);
  JNI_FN(SetStaticIntField); JNI_FN(SetStaticLongField); JNI_FN(SetStaticFloatField); JNI_FN(SetStaticDoubleField);
  JNI_FN(NewString); JNI_FN(GetStringLength); JNI_FN(GetStringChars); JNI_FN(ReleaseStringChars);
  JNI_FN(NewStringUTF); JNI_FN(GetStringUTFLength); JNI_FN(GetStringUTFChars); JNI_FN(ReleaseStringUTFChars);
  JNI_FN(GetArrayLength); JNI_FN(NewObjectArray); JNI_FN(GetObjectArrayElement); JNI_FN(SetObjectArrayElement);
  JNI_FN(NewBooleanArray); JNI_FN(NewByteArray); JNI_FN(NewCharArray); JNI_FN(NewShortArray); JNI_FN(NewIntArray);
  JNI_FN(NewLongArray); JNI_FN(NewFloatArray); JNI_FN(NewDoubleArray); JNI_FN(GetBooleanArrayElements);
  JNI_FN(GetByteArrayElements); JNI_FN(GetCharArrayElements); JNI_FN(GetShortArrayElements);
  JNI_FN(GetIntArrayElements); JNI_FN(GetLongArrayElements); JNI_FN(GetFloatArrayElements);
  JNI_FN(GetDoubleArrayElements); JNI_FN(ReleaseBooleanArrayElements); JNI_FN(ReleaseByteArrayElements);
  JNI_FN(ReleaseCharArrayElements); JNI_FN(ReleaseShortArrayElements); JNI_FN(ReleaseIntArrayElements);
  JNI_FN(ReleaseLongArrayElements); JNI_FN(ReleaseFloatArrayElements); JNI_FN(ReleaseDoubleArrayElements);
  JNI_FN(GetBooleanArrayRegion); JNI_FN(GetByteArrayRegion); JNI_FN(GetCharArrayRegion); JNI_FN(GetShortArrayRegion);
  JNI_FN(GetIntArrayRegion); JNI_FN(GetLongArrayRegion); JNI_FN(GetFloatArrayRegion); JNI_FN(GetDoubleArrayRegion);
  JNI_FN(SetBooleanArrayRegion); JNI_FN(SetByteArrayRegion); JNI_FN(SetCharArrayRegion); JNI_FN(SetShortArrayRegion);
  JNI_FN(SetIntArrayRegion); JNI_FN(SetLongArrayRegion); JNI_FN(SetFloatArrayRegion); JNI_FN(SetDoubleArrayRegion);
  JNI_FN(UnregisterNatives); JNI_FN(MonitorEnter); JNI_FN(MonitorExit); JNI_FN(GetStringRegion);
  JNI_FN(GetStringUTFRegion); JNI_FN(GetPrimitiveArrayCritical); JNI_FN(ReleasePrimitiveArrayCritical);
  JNI_FN(GetStringCritical); JNI_FN(ReleaseStringCritical); JNI_FN(NewWeakGlobalRef); JNI_FN(DeleteWeakGlobalRef);
  JNI_FN(ExceptionCheck); JNI_FN(NewDirectByteBuffer); JNI_FN(GetDirectBufferAddress);
  JNI_FN(GetDirectBufferCapacity); JNI_FN(GetObjectRefType);
  // Those with a method's arguments in registers and on the stack, or in a va_list.
#define CALLS(T) \
  CALL_FN(Call##T##Method, Call##T##MethodA, false, false) CALL_FN(Call##T##MethodV, Call##T##MethodA, false, true) \
  CALL_FN(CallStatic##T##Method, CallStatic##T##MethodA, false, false) CALL_FN(CallStatic##T##MethodV, CallStatic##T##MethodA, false, true) \
  CALL_FN(CallNonvirtual##T##Method, CallNonvirtual##T##MethodA, true, false) CALL_FN(CallNonvirtual##T##MethodV, CallNonvirtual##T##MethodA, true, true)
  CALLS(Object) CALLS(Boolean) CALLS(Byte) CALLS(Char) CALLS(Short) CALLS(Int) CALLS(Long) CALLS(Float) CALLS(Double) CALLS(Void)
  CALL_FN(NewObject, NewObjectA, false, false) CALL_FN(NewObjectV, NewObjectA, false, true)
#undef CALLS
  ENV_FN(GetMethodID, g_GetMethodID);
  ENV_FN(GetStaticMethodID, g_GetStaticMethodID);
  ENV_FN(GetJavaVM, g_GetJavaVM);
  VM_FN(AttachCurrentThreadAsDaemon, g_AttachCurrentThreadAsDaemon);
  VM_FN(DetachCurrentThread, +[](JavaVM *vm) { return vm->DetachCurrentThread(); });
  VM_FN(DestroyJavaVM, +[](JavaVM *) { return (jint) JNI_ERR; });
}

// ---- loading ----

static ecv_lib *lib_of(uint64_t addr) {
  for (auto *l : libs)
    if (addr - l->base < l->span) return l;
  return nullptr;
}

static void init_once() {
  static std::once_flag once;
  std::call_once(once, [] {
    init_libc();
    init_jni();
#ifdef ECV_GLES
    init_gles();
#endif
    for (const EcvExtension &e : extensions())
      if (e.init) e.init();
  });
}

// An import's address: another translated library's export (in load order), the runtime's data, its
// functions. 0 if there is none.
static uint64_t find_symbol(const std::string &name) {
  for (auto *l : libs) {
    auto it = l->exports.find(name);
    if (it != l->exports.end()) return it->second;
  }
  auto d = data_syms.find(name);
  if (d != data_syms.end()) return d->second;
  auto t = thunk_by_name.find(name);
  return t != thunk_by_name.end() ? t->second : 0;
}

// thread_local variables: the code calls a TLS descriptor's first word with X0 = the descriptor, and adds
// the result to TPIDR_EL0. Only X0 may change. The second word points to the variable's place.
struct TlsVar {
  ecv_lib *lib;
  uint64_t offset;
};
static void tls_resolve(State *st) {
  auto *var = (const TlsVar *) (uintptr_t) ((const uint64_t *) (uintptr_t) st->gpr.x0.qword)[1];
  Thread *t = thread();
  void *&block = t->tls_blocks[var->lib];
  if (!block) {
    ecv_lib *l = var->lib;
    uint64_t align = std::max<uint64_t>(l->tls_align, 16);
    block = aligned_alloc(align, (l->tls_memsz + align - 1) & ~(align - 1));
    if (!block) die("%s: no memory for thread_local variables", l->d->name);
    memset(block, 0, l->tls_memsz);
    memcpy(block, (void *) (uintptr_t) l->tls_image, l->tls_filesz);
  }
  st->gpr.x0.qword = (uint64_t) (uintptr_t) block + var->offset - st->sr.tpidr_el0.qword;
}

struct Ehdr {
  uint8_t ident[16];
  uint16_t type, machine;
  uint32_t version;
  uint64_t entry, phoff, shoff;
  uint32_t flags;
  uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct Phdr {
  uint32_t type, flags;
  uint64_t offset, vaddr, paddr, filesz, memsz, align;
};
struct Shdr {
  uint32_t name, type;
  uint64_t flags, addr, offset, size;
  uint32_t link, info;
  uint64_t addralign, entsize;
};
struct Sym {
  uint32_t name;
  uint8_t info, other;
  uint16_t shndx;
  uint64_t value, size;
};
struct Rela {
  uint64_t offset, info;
  int64_t addend;
};

ecv_lib *ecv_load(const ecv_desc *d) {
  init_once();
  auto *l = new ecv_lib{};
  l->d = d;
  l->link = *d->link;
  const uint8_t *elf = d->elf;
  auto *eh = (const Ehdr *) elf;
  auto *ph = (const Phdr *) (elf + eh->phoff);
  auto *sh = (const Shdr *) (elf + eh->shoff);
  for (int i = 0; i < eh->phnum; i++)
    if (ph[i].type == 1) l->span = std::max(l->span, ph[i].vaddr + ph[i].memsz - l->link);
  l->span = (l->span + 0xffff) & ~0xffffULL;
  l->mem = (uint8_t *) aligned_alloc(0x10000, l->span);
  memset(l->mem, 0, l->span);
  l->base = (uint64_t) (uintptr_t) l->mem;
  l->bias = l->base - l->link;
  *d->base = l->base;
  for (int i = 0; i < eh->phnum; i++)
    if (ph[i].type == 1) memcpy(l->mem + (ph[i].vaddr - l->link), elf + ph[i].offset, ph[i].filesz);
  for (int i = 0; i < eh->phnum; i++)
    if (ph[i].type == 7)  // PT_TLS
      l->tls_image = ph[i].vaddr + l->bias, l->tls_filesz = ph[i].filesz, l->tls_memsz = ph[i].memsz,
      l->tls_align = ph[i].align;
  for (int i = 0; i < eh->phnum; i++) {
    Phdr p = ph[i];
    if (p.type != 0x6474e551 /* PT_GNU_STACK: no address */) p.vaddr -= l->link, p.paddr -= l->link;
    l->phdrs.insert(l->phdrs.end(), (uint8_t *) &p, (uint8_t *) (&p + 1));
  }

  for (int i = 0; i < eh->shnum; i++) {
    if (sh[i].type != 11) continue;  // SHT_DYNSYM
    const char *strs = (const char *) elf + sh[sh[i].link].offset;
    auto *syms = (const Sym *) (elf + sh[i].offset);
    for (size_t k = 0; k < sh[i].size / sizeof(Sym); k++)
      if (syms[k].shndx && syms[k].name && syms[k].info >> 4 && (syms[k].info & 15) != 6 /* STT_TLS */) l->exports[strs + syms[k].name] = syms[k].value + l->bias;
  }
  for (int i = 0; i < eh->shnum; i++) {
    if (sh[i].type != 4) continue;  // SHT_RELA
    auto &symtab = sh[sh[i].link];
    auto *syms = (const Sym *) (elf + symtab.offset);
    const char *strs = (const char *) elf + sh[symtab.link].offset;
    for (auto *r = (const Rela *) (elf + sh[i].offset); (const uint8_t *) r < elf + sh[i].offset + sh[i].size; r++) {
      uint32_t type = r->info & 0xffffffff, si = r->info >> 32;
      auto *where = (uint64_t *) (l->mem + (r->offset - l->link));
      if (type == 1027) {  // RELATIVE
        *where = r->addend + l->bias;
      } else if (type == 1025 || type == 1026 || type == 257) {  // GLOB_DAT JUMP_SLOT ABS64
        const Sym &s = syms[si];
        std::string name = strs + s.name;
        uint64_t v;
        if (s.shndx) {
          v = s.value + l->bias;
        } else {
          v = find_symbol(name);
          if (!v && s.info >> 4 != 2)  // a weak import that nothing defines is 0
            v = add_thunk("unresolved import " + name, [](State *st) {
              die("%s", thunks[(st->gpr.pc.qword - THUNK) / 4].first.c_str());
            });
        }
        *where = v + (type == 257 ? r->addend : 0);
      } else if (type == 1031) {  // TLSDESC
        if (si && !syms[si].shndx) die("%s: thread_local %s is in another library", d->name, strs + syms[si].name);
        where[0] = add_thunk("tlsdesc", tls_resolve);
        where[1] = (uint64_t) (uintptr_t) new TlsVar{l, (si ? syms[si].value : 0) + r->addend};
      } else if (type != 0) {
        die("%s: relocation type %u is not supported", d->name, type);
      }
    }
  }

  for (size_t i = 0; d->fun_vmas[i]; i++)  // a null pointer: in a cold module not loaded yet (tools/pieces.cpp)
    l->funcs.push_back({d->fun_vmas[i], (EcvFunc) d->fun_ptrs[i]});
  std::sort(l->funcs.begin(), l->funcs.end());
  for (size_t i = 0; i < *d->nblocks; i++) {
    auto &m = l->blocks[d->block_fn_vmas[i]];
    auto **ptrs = (void **) d->block_ptrs[i];
    for (size_t j = 0; j < d->block_sizes[i]; j++) m[d->block_vmas[i][j]] = ptrs[j];
  }
  libs.push_back(l);

  for (int i = 0; i < eh->shnum; i++) {
    const char *n = (const char *) elf + sh[eh->shstrndx].offset + sh[i].name;
    if (strcmp(n, ".init_array")) continue;
    auto *fns = (uint64_t *) (l->mem + (sh[i].addr - l->link));
    for (size_t k = 0; k < sh[i].size / 8; k++)
      if (fns[k] && fns[k] != ~0ULL) ecv_call(l, fns[k], nullptr, 0, nullptr, 0, nullptr);
  }
  return l;
}

uint64_t ecv_sym(ecv_lib *l, const char *name) {
  auto it = l->exports.find(name);
  return it == l->exports.end() ? 0 : it->second;
}

jint ecv_onload(ecv_lib *l, JavaVM *vm) {
  for (const EcvExtension &e : extensions())
    if (e.onload) e.onload(vm);
  uint64_t f = ecv_sym(l, "JNI_OnLoad");
  if (!f) return JNI_VERSION_1_6;
  uint64_t x[2] = {ecv_guest_vm(vm), 0};
  return (jint) ecv_call(l, f, x, 2, nullptr, 0, nullptr);
}

#ifdef ECV_MODULES
#include "modules.inc"
#ifdef ECV_JIT
#include <set>
#include "jit.inc"
#endif
#else
static inline void need_modules() {}
static inline void count_modules() {}
static inline bool load_cold(ecv_lib *, const ecv_desc *, std::vector<std::pair<uint64_t, EcvFunc>> &) { return false; }
#endif

// ---- calling ----

static EcvFunc find(ecv_lib *l, uint64_t link_addr, bool exact) {
  auto it = std::lower_bound(l->funcs.begin(), l->funcs.end(), link_addr,
                             [](auto &a, uint64_t v) { return a.first < v; });
  if (it != l->funcs.end() && it->first == link_addr) return __atomic_load_n(&it->second, __ATOMIC_ACQUIRE);
  if (exact || it == l->funcs.begin()) return nullptr;
  return __atomic_load_n(&(it - 1)->second, __ATOMIC_ACQUIRE);
}

static void dispatch(uint8_t *arena, State &st, uint64_t addr, ecv_lib *from, bool exact) {
  if (addr - THUNK < 4 * thunks.size()) {
    st.gpr.pc.qword = addr;
    thunks[(addr - THUNK) / 4].second(&st);
    return;
  }
  need_modules();
  ecv_lib *l = from && addr - from->base < from->span ? from : lib_of(addr);
  if (!l) die("call to 0x%llx: not in a translated library", (unsigned long long) addr);
  EcvFunc f = find(l, addr - l->bias, exact);
  if (!f && load_cold(l, l->d, l->funcs)) f = find(l, addr - l->bias, exact);
#ifdef ECV_JIT
  if (!f && !l->d->fun_vmas[0]) f = jit_function(l, addr), exact = true;  // a library loaded without a module: translated now
#endif
  need_modules();  // (another thread may have just loaded the module f is in)
  if (!f)
    die("call to %s+0x%llx (from 0x%llx): no lifted function there", l->d->name, (unsigned long long) (addr - l->base),
        (unsigned long long) (st.gpr.x30.qword - l->base));
  // Only a function with an indirect jump takes any of its instructions as its start; another would silently begin
  // at its first one.
  if (!exact && !find(l, addr - l->bias, true)) {
    auto at = std::upper_bound(l->funcs.begin(), l->funcs.end(), addr - l->bias, [](uint64_t v, auto &a) { return v < a.first; });
    if (!l->blocks.count((at - 1)->first))
      die("jump to %s+0x%llx: the middle of a lifted function", l->d->name, (unsigned long long) (addr - l->base));
  }
  st.gpr.pc.qword = addr;
  f(arena, &st, addr, l);
}

static uint64_t call_guest(ecv_lib *l, uint64_t addr, const uint64_t *x, int nx, const uint64_t *v, int nv,
                           uint64_t *v0, uint64_t x30, const uint64_t *stack, int ns) {
  Thread *t = thread();
  check_host_stack();
  State saved;
  memcpy(&saved, &t->st, sizeof(State));  // a nested call (guest -> host -> guest) keeps the outer registers
  State &st = t->st;
  for (int i = 0; i < nx; i++) ((Reg *) ((uint8_t *) &st.gpr.x0 + 16 * i))->qword = x[i];
  for (int i = 0; i < nv; i++) st.simd.v[i] = v[i];
  st.gpr.x30.qword = x30;
  const uint64_t below = (8 * ns + 15) & ~15;  // the arguments that have no register
  st.gpr.sp.qword -= below;
  if (ns) memcpy((void *) (uintptr_t) st.gpr.sp.qword, stack, 8 * ns);
  dispatch(nullptr, st, addr, l, true);
  st.gpr.sp.qword += below;
  uint64_t r = st.gpr.x0.qword;
  if (v0) v0[0] = (uint64_t) st.simd.v[0];
  if (saved.gpr.sp.qword != st.gpr.sp.qword) die("guest stack not balanced");
  memcpy(&t->st, &saved, sizeof(State));
  return r;
}

// From the host (a native method called by the JVM): the guest's stack ends here for its unwinder, and
// nothing resumes a frame on the other side.
uint64_t ecv_call(ecv_lib *l, uint64_t addr, const uint64_t *x, int nx, const uint64_t *v, int nv, uint64_t *v0) {
  return ecv_call_stack(l, addr, x, nx, v, nv, nullptr, 0, v0);
}
uint64_t ecv_call_stack(ecv_lib *l, uint64_t addr, const uint64_t *x, int nx, const uint64_t *v, int nv,
                        const uint64_t *stack, int ns, uint64_t *v0) {
  count_modules();
  Thread *t = thread();
  Guard g;
  g.prev = t->guards, g.sp = t->st.gpr.sp.qword, g.host = true;
  t->guards = &g;
#ifdef ECV_JVM
  snap_js_ffi_depth++;
#endif
  uint64_t r = call_guest(l, addr, x, nx, v, nv, v0, 0, stack, ns);
#ifdef ECV_JVM
  snap_js_ffi_depth--;
#endif
  t->guards = g.prev;
  return r;
}

// ---- exceptions and longjmp ----
//
// The guest's own unwinder walks the guest stack (dl_iterate_phdr gives it the tables) and runs the
// personality routines. Both it and longjmp end by loading every register and going to an address in a
// function further up: ecv_resume. The host frames of the calls in between have to go, then that function
// restarts at the address. eh.py finds the functions this can happen to; rebias.cpp has them run under
// ecv_guard.

#ifdef __wasm__
// wasm's own exceptions, with a tag no C++ code catches: they work in a module linked with Emscripten's
// JavaScript ones (java.wasm: -fexceptions) and with Asyncify. ecv_try returns 0, or what was thrown.
#ifndef __wasm_exception_handling__
#error "build with -mexception-handling"
#endif
__asm__(
    "  .globaltype __stack_pointer, i32\n"
    "  .tagtype ecv_resume_tag i32\n"
    "  .globl ecv_resume_tag\n"
    "ecv_resume_tag:\n"
    "  .section .text.ecv_try,\"\",@\n"
    "  .globl ecv_try\n"
    "  .type ecv_try,@function\n"
    "ecv_try:\n"
    "  .functype ecv_try (i32, i32, i32, i64, i32) -> (i32)\n"
    "  .local i32\n"
    "  global.get __stack_pointer\n"
    "  local.set 5\n"
    "  try i32\n"
    "  local.get 1\n"
    "  local.get 2\n"
    "  local.get 3\n"
    "  local.get 4\n"
    "  local.get 0\n"
    "  call_indirect (i32, i32, i64, i32) -> ()\n"
    "  i32.const 0\n"
    "  catch ecv_resume_tag\n"
    "  local.get 5\n"
    "  global.set __stack_pointer\n"
    "  end_try\n"
    "  end_function\n"
    "  .section .text.ecv_throw,\"\",@\n"
    "  .globl ecv_throw\n"
    "  .type ecv_throw,@function\n"
    "ecv_throw:\n"
    "  .functype ecv_throw (i32) -> ()\n"
    "  local.get 0\n"
    "  throw ecv_resume_tag\n"
    "  end_function\n");
extern "C" Guard *ecv_try(EcvFunc fn, uint8_t *arena, State *st, uint64_t pc, ecv_lib *l);
extern "C" void ecv_throw(Guard *to);
#endif

extern "C" void ecv_guard(EcvFunc body, uint8_t *arena, State *st, uint64_t pc, ecv_lib *l) {
  Thread *t = thread();
  check_host_stack();
  Guard g;
  g.prev = t->guards, g.sp = st->gpr.sp.qword, g.host = false;
  t->guards = &g;
#ifdef __wasm__
  while (Guard *to = ecv_try(body, arena, st, pc, l)) {
    if (to != &g) ecv_throw(to);
    pc = t->resume_pc;
  }
#else
  if (_setjmp(g.env)) body(arena, st, t->resume_pc, l);
  else body(arena, st, pc, l);
#endif
  t->guards = g.prev;
}

#include "fibers.inc"

// The registers are loaded: continue at X30, in the frame whose SP is SP. That is the innermost guarded
// call entered above SP (a function with a frame to come back to has moved SP since its entry).
extern "C" void ecv_resume(State *st) {
  Thread *t = thread();
  uint64_t pc = st->gpr.x30.qword, sp = st->gpr.sp.qword;
  Guard *g = t->guards;
  while (g && !g->host && g->sp <= sp) g = g->prev;
  if (!g || g->host) {
    ecv_lib *l = lib_of(pc);
    die("an exception or longjmp to %s+0x%llx: %s", l ? l->d->name : "?", (unsigned long long) (l ? pc - l->base : pc),
        g ? "its frame is on the other side of a call from the host" : "no such frame");
  }
  t->guards = g;
  t->resume_pc = pc;
  st->gpr.pc.qword = pc;
#ifdef __wasm__
  ecv_throw(g);
#else
  _longjmp(g->env, 1);
#endif
}

// ---- intrinsics called by the lifted code ----

extern "C" {
void __remill_function_call(uint8_t *arena, State &st, uint64_t addr, ecv_lib *l) {
  dispatch(arena, st, addr, l, true);
}
void __remill_jump(uint8_t *arena, State &st, uint64_t addr, ecv_lib *l) { dispatch(arena, st, addr, l, false); }
void __remill_function_return(uint8_t *, State &, uint64_t, ecv_lib *) {}
void __remill_missing_block(uint8_t *, State &st, uint64_t, ecv_lib *) {
  die("missing block at 0x%llx", (unsigned long long) st.gpr.pc.qword);
}
void __remill_error(uint8_t *, State &, uint64_t addr, ecv_lib *) {
  die("__remill_error at 0x%llx", (unsigned long long) addr);
}
// An instruction the lifter has no translation for: interpreted, from the library's own image.
void (*ecv_untranslated)(uint32_t word);
void __ecv_warning(uint8_t *, State &st, uint64_t addr, ecv_lib *l) {
  uint32_t w;
  memcpy(&w, (const void *) (uintptr_t) addr, 4);
  if (ecv_interp(&st, w, false)) return;
  if (ecv_untranslated) ecv_untranslated(w);
  else
    die("%s+0x%llx: no translation of the instruction %08x", l ? l->d->name : "?", (unsigned long long) (l ? addr - l->base : addr), w);
}
void __remill_async_hyper_call(uint8_t *, State &, uint64_t, ecv_lib *) {}
void __remill_syscall_tranpoline_call(uint8_t *, State &st, ecv_lib *) {
  die("guest system call %llu", (unsigned long long) st.gpr.x8.qword);
}
uint64_t *_ecv_get_indirectbr_block_address(ecv_lib *l, uint64_t fn, uint64_t bb) {
  auto f = l->blocks.find(fn - l->bias);
  if (f == l->blocks.end()) die("indirect branch: 0x%llx is not a lifted function", (unsigned long long) fn);
  auto b = f->second.find(bb - l->bias);
  if (b == f->second.end()) b = f->second.find(UINT64_MAX);  // L_far_jump: __remill_jump
  return (uint64_t *) b->second;
}
void _ecv_unreached(uint64_t v) { die("unreachable (0x%llx)", (unsigned long long) v); }
}

// remill's flag/compare annotations (the value is the result), barriers and undefined values.
extern "C" {
bool __remill_flag_computation_sign(bool r, ...) { return r; }
bool __remill_flag_computation_zero(bool r, ...) { return r; }
bool __remill_flag_computation_overflow(bool r, ...) { return r; }
bool __remill_flag_computation_carry(bool r, ...) { return r; }
bool __remill_compare_sle(bool r) { return r; }
bool __remill_compare_slt(bool r) { return r; }
bool __remill_compare_sge(bool r) { return r; }
bool __remill_compare_sgt(bool r) { return r; }
bool __remill_compare_ule(bool r) { return r; }
bool __remill_compare_ult(bool r) { return r; }
bool __remill_compare_ugt(bool r) { return r; }
bool __remill_compare_uge(bool r) { return r; }
bool __remill_compare_eq(bool r) { return r; }
bool __remill_compare_neq(bool r) { return r; }
void __remill_barrier_load_load(void *) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
void __remill_barrier_load_store(void *) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
void __remill_barrier_store_load(void *) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
void __remill_barrier_store_store(void *) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
void __remill_mark_as_used(void *) {}
uint8_t __remill_undefined_8() { return 0; }
uint16_t __remill_undefined_16() { return 0; }
uint32_t __remill_undefined_32() { return 0; }
uint64_t __remill_undefined_64() { return 0; }
float __remill_undefined_f32() { return 0; }
double __remill_undefined_f64() { return 0; }
}

#ifdef ECV_JVM
#include "jvm.inc"
#endif
