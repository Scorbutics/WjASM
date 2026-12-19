// One benchmark, three ways to get graphics-path's natives:
//   - LOADED (default): a prebuilt Android .so (arm64 or x86_64), mapped by the small ELF loader below,
//     its 8 libc imports resolved to this program's own; built static with the NDK (bionic), so it runs
//     on a plain Linux kernel: natively for x86_64, inside unkernel for arm64.
//   - LINKED (-DLINKED): the library built from source and linked in (emcc: wasm, the A path's code
//     without the JVM around it).
// A fake JNIEnv implements exactly what the library calls. Workloads:
//   conic N  : ConicConverter.internalConicToQuadratics over 64 fixed conics, N calls
//   iter N   : PathIteratorPreApi34Impl over a synthetic 256-verb path (PathRef30 layout), N passes
//   kdf N SIZE : PSDK's libepsakdf, deriveV4Native (HKDF-SHA-256, two keys) over a SIZE-byte input, N calls
// Output: one line per workload, with calls, ns per call and two checksums (a float sum, and an FNV-1a
// over the float bits, which only matches when the arithmetic is bit-identical).
//
//   harness <libpath|-> conic N | iter N | all N | kdf N SIZE
#include <jni.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef LINKED
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static double now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e9 + t.tv_nsec;
}

// ---- the fake JVM --------------------------------------------------------------------------------
enum { K_CLASS = 1, K_FARRAY, K_PATH, K_OBJ };
typedef struct { int kind; const char* name; } FakeClass;
typedef struct { int kind; int len; float* data; } FakeFArray;
typedef struct { int kind; int len; jbyte* data; } FakeBArray;
typedef struct { int kind; jlong nativePath; } FakePath;
typedef struct { int kind; } FakeObj;

static FakeClass cPath = {K_CLASS, "android/graphics/Path"};
static FakeClass cIter = {K_CLASS, "androidx/graphics/path/PathIteratorPreApi34Impl"};
static FakeClass cConv = {K_CLASS, "androidx/graphics/path/ConicConverter"};
static FakeObj theObj = {K_OBJ};

typedef jlong (*create_fn)(JNIEnv*, jobject, jobject, jint, jfloat);
typedef void (*destroy_fn)(JNIEnv*, jobject, jlong);
typedef jboolean (*hasnext_fn)(JNIEnv*, jobject, jlong);
typedef jint (*next_fn)(JNIEnv*, jobject, jlong, jfloatArray, jint);
typedef jint (*conic_fn)(JNIEnv*, jobject, jfloatArray, jint, jfloatArray, jfloat, jfloat);
static create_fn n_create;
static destroy_fn n_destroy;
static hasnext_fn n_hasnext;
static next_fn n_next;
static conic_fn n_conic;
static long jni_calls;

static void trap(void) { fprintf(stderr, "harness: unimplemented JNI function called\n"); abort(); }

static jclass FindClass(JNIEnv* e, const char* n) {
  jni_calls++;
  if (!strcmp(n, cPath.name)) return (jclass)&cPath;
  if (!strcmp(n, cIter.name)) return (jclass)&cIter;
  if (!strcmp(n, cConv.name)) return (jclass)&cConv;
  fprintf(stderr, "harness: FindClass %s\n", n);
  return NULL;
}
static jfieldID GetFieldID(JNIEnv* e, jclass c, const char* n, const char* s) {
  jni_calls++;
  return (c == (jclass)&cPath && !strcmp(n, "mNativePath") && !strcmp(s, "J")) ? (jfieldID)1 : NULL;
}
static jint RegisterNatives(JNIEnv* e, jclass c, const JNINativeMethod* m, jint n) {
  jni_calls++;
  for (int i = 0; i < n; i++) {
    const char* nm = m[i].name;
    void* f = m[i].fnPtr;
    if (!strcmp(nm, "createInternalPathIterator")) n_create = (create_fn)f;
    else if (!strcmp(nm, "destroyInternalPathIterator")) n_destroy = (destroy_fn)f;
    else if (!strcmp(nm, "internalPathIteratorHasNext")) n_hasnext = (hasnext_fn)f;
    else if (!strcmp(nm, "internalPathIteratorNext")) n_next = (next_fn)f;
    else if (!strcmp(nm, "internalConicToQuadratics")) n_conic = (conic_fn)f;
  }
  return JNI_OK;
}
static void DeleteLocalRef(JNIEnv* e, jobject o) { jni_calls++; }
static jlong GetLongField(JNIEnv* e, jobject o, jfieldID f) { jni_calls++; return ((FakePath*)o)->nativePath; }
static jsize GetArrayLength(JNIEnv* e, jarray a) { jni_calls++; return ((FakeFArray*)a)->len; }
static jfloat* GetFloatArrayElements(JNIEnv* e, jfloatArray a, jboolean* c) {
  jni_calls++;
  if (c) *c = JNI_FALSE;
  return ((FakeFArray*)a)->data;
}
static void ReleaseFloatArrayElements(JNIEnv* e, jfloatArray a, jfloat* p, jint mode) { jni_calls++; }
static jbyte* GetByteArrayElements(JNIEnv* e, jbyteArray a, jboolean* c) {
  jni_calls++;
  if (c) *c = JNI_FALSE;
  return ((FakeBArray*)a)->data;
}
static void ReleaseByteArrayElements(JNIEnv* e, jbyteArray a, jbyte* p, jint mode) { jni_calls++; }
static FakeBArray result_array;
static jbyte result_bytes[64];
static jbyteArray NewByteArray(JNIEnv* e, jsize n) {
  jni_calls++;
  result_array = (FakeBArray){K_FARRAY, n, result_bytes};
  return (jbyteArray)&result_array;
}
static void SetByteArrayRegion(JNIEnv* e, jbyteArray a, jsize off, jsize len, const jbyte* buf) {
  jni_calls++;
  memcpy(((FakeBArray*)a)->data + off, buf, len);
}
static void SetFloatArrayRegion(JNIEnv* e, jfloatArray a, jsize off, jsize len, const jfloat* buf) {
  jni_calls++;
  memcpy(((FakeFArray*)a)->data + off, buf, len * sizeof(float));
}

static struct JNINativeInterface fns;
static JNIEnv env = &fns;
static jint GetEnv(JavaVM* vm, void** out, jint v) { *out = &env; return JNI_OK; }
static struct JNIInvokeInterface vmfns;
static JavaVM vm = &vmfns;

static void init_jni(void) {
  void** p = (void**)&fns;
  for (size_t i = 0; i < sizeof(fns) / sizeof(void*); i++) p[i] = (void*)trap;
  fns.FindClass = FindClass;
  fns.GetFieldID = GetFieldID;
  fns.RegisterNatives = RegisterNatives;
  fns.DeleteLocalRef = DeleteLocalRef;
  fns.GetLongField = GetLongField;
  fns.GetArrayLength = GetArrayLength;
  fns.GetFloatArrayElements = GetFloatArrayElements;
  fns.ReleaseFloatArrayElements = ReleaseFloatArrayElements;
  fns.SetFloatArrayRegion = SetFloatArrayRegion;
  fns.GetByteArrayElements = GetByteArrayElements;
  fns.ReleaseByteArrayElements = ReleaseByteArrayElements;
  fns.NewByteArray = NewByteArray;
  fns.SetByteArrayRegion = SetByteArrayRegion;
  void** q = (void**)&vmfns;
  for (size_t i = 0; i < sizeof(vmfns) / sizeof(void*); i++) q[i] = (void*)trap;
  vmfns.GetEnv = GetEnv;
}

// ---- getting JNI_OnLoad ----------------------------------------------------------------------------
typedef jint (*onload_fn)(JavaVM*, void*);
typedef jbyteArray (*kdf_fn)(JNIEnv*, jobject, jbyteArray, jbyteArray, jint);

#ifdef LINKED
jint gpath_JNI_OnLoad(JavaVM*, void*);
jbyteArray Java_com_psdk_zip_EpsaKdfNative_deriveV4Native(JNIEnv*, jobject, jbyteArray, jbyteArray, jint);
// bionic's android_get_device_api_level() is __system_property_get("ro.build.version.sdk") + atoi; the
// wasm build gets this instead (see compat/android/api-level.h).
int harness_api_level = 30;
static void* lib_sym(const char* path, const char* name) {
  if (!strcmp(name, "JNI_OnLoad")) return (void*)gpath_JNI_OnLoad;
  return (void*)Java_com_psdk_zip_EpsaKdfNative_deriveV4Native;
}
#elif defined(TRANSLATED)
// Option C: the shipped arm64 libraries, translated to this host's code by nativelib/c/lift.sh and linked
// in (gpath.lib.bc, kdf.lib.bc); nativelib/c/rt runs them.
#include "ecv.h"
ECV_DESC(gpath);
ECV_DESC(kdf);
static ecv_lib* gpath_lib;
static jint translated_onload(JavaVM* vm, void* reserved) { return ecv_onload(gpath_lib, vm); }
static void* lib_sym(const char* path, const char* name) {
  if (!strcmp(name, "JNI_OnLoad")) {
    gpath_lib = ecv_load(&gpath_desc);
    return (void*)translated_onload;
  }
  ecv_lib* k = ecv_load(&kdf_desc);
  return ecv_bridge(k, ecv_sym(k, name), "([B[BI)[B");
}
#else
// The library's imports, resolved to this (bionic) program's own functions.
extern int __cxa_atexit(void (*)(void*), void*, void*);
extern void __cxa_finalize(void*);
extern int __register_atfork(void (*)(void), void (*)(void), void (*)(void), void*);
extern void __stack_chk_fail(void);
extern void* __memset_chk(void*, int, size_t, size_t);
extern void* __memcpy_chk(void*, const void*, size_t, size_t);
static int prop_get(const char* name, char* value) {
  // The synthetic path below has the PathRef30 layout: say API 30.
  if (!strcmp(name, "ro.build.version.sdk")) { strcpy(value, "30"); return 2; }
  value[0] = 0;
  return 0;
}
static int noop_atexit(void (*f)(void*), void* a, void* d) { return 0; }
static void noop_finalize(void* d) {}
static int noop_atfork(void (*a)(void), void (*b)(void), void (*c)(void), void* d) { return 0; }
static struct { const char* name; void* addr; } imports[] = {
    {"__cxa_finalize", (void*)noop_finalize}, {"__cxa_atexit", (void*)noop_atexit},
    {"__register_atfork", (void*)noop_atfork}, {"__stack_chk_fail", (void*)__stack_chk_fail},
    {"__system_property_get", (void*)prop_get}, {"atoi", (void*)atoi},
    {"malloc", (void*)malloc}, {"free", (void*)free},
    {"memcpy", (void*)memcpy}, {"__memset_chk", (void*)__memset_chk}, {"__memcpy_chk", (void*)__memcpy_chk},
};

#if defined(__aarch64__)
#define R_RELATIVE R_AARCH64_RELATIVE
#define R_JUMP_SLOT R_AARCH64_JUMP_SLOT
#define R_GLOB_DAT R_AARCH64_GLOB_DAT
#define R_ABS64 R_AARCH64_ABS64
#else
#define R_RELATIVE R_X86_64_RELATIVE
#define R_JUMP_SLOT R_X86_64_JUMP_SLOT
#define R_GLOB_DAT R_X86_64_GLOB_DAT
#define R_ABS64 R_X86_64_64
#endif

// Maps an ELF64 shared object: PT_LOAD segments, RELA/JMPREL relocations of the four kinds a small
// NDK library uses, imports from the table above. No TLS, no init_array (graphics-path and epsakdf have
// none), no other libraries. Returns the address of the exported symbol NAME.
static void* lib_sym(const char* path, const char* name) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) { perror(path); exit(1); }
  struct stat st;
  fstat(fd, &st);
  uint8_t* f = malloc(st.st_size);
  if (read(fd, f, st.st_size) != st.st_size) { perror("read"); exit(1); }
  close(fd);
  Elf64_Ehdr* eh = (Elf64_Ehdr*)f;
  Elf64_Phdr* ph = (Elf64_Phdr*)(f + eh->e_phoff);
  uint64_t span = 0;
  for (int i = 0; i < eh->e_phnum; i++)
    if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr + ph[i].p_memsz > span) span = ph[i].p_vaddr + ph[i].p_memsz;
  uint8_t* base = mmap(NULL, span, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) { perror("mmap"); exit(1); }
  Elf64_Dyn* dyn = NULL;
  for (int i = 0; i < eh->e_phnum; i++) {
    if (ph[i].p_type == PT_LOAD) memcpy(base + ph[i].p_vaddr, f + ph[i].p_offset, ph[i].p_filesz);
    if (ph[i].p_type == PT_DYNAMIC) dyn = (Elf64_Dyn*)(base + ph[i].p_vaddr);
  }
  Elf64_Sym* sym = NULL;
  const char* str = NULL;
  Elf64_Rela *rela = NULL, *jmp = NULL;
  uint64_t relasz = 0, jmpsz = 0;
  for (Elf64_Dyn* d = dyn; d->d_tag != DT_NULL; d++) {
    switch (d->d_tag) {
      case DT_SYMTAB: sym = (Elf64_Sym*)(base + d->d_un.d_ptr); break;
      case DT_STRTAB: str = (const char*)(base + d->d_un.d_ptr); break;
      case DT_RELA: rela = (Elf64_Rela*)(base + d->d_un.d_ptr); break;
      case DT_RELASZ: relasz = d->d_un.d_val; break;
      case DT_JMPREL: jmp = (Elf64_Rela*)(base + d->d_un.d_ptr); break;
      case DT_PLTRELSZ: jmpsz = d->d_un.d_val; break;
      case DT_INIT_ARRAY: case DT_INIT: case DT_TLSDESC_PLT: case DT_RELR:
        fprintf(stderr, "harness: unsupported dynamic tag %lld\n", (long long)d->d_tag); exit(1);
    }
  }
  for (int pass = 0; pass < 2; pass++) {
    Elf64_Rela* r = pass ? jmp : rela;
    uint64_t n = (pass ? jmpsz : relasz) / sizeof(Elf64_Rela);
    for (uint64_t i = 0; i < n; i++) {
      uint64_t* where = (uint64_t*)(base + r[i].r_offset);
      uint32_t type = ELF64_R_TYPE(r[i].r_info), si = ELF64_R_SYM(r[i].r_info);
      if (type == R_RELATIVE) { *where = (uint64_t)base + r[i].r_addend; continue; }
      if (type != R_JUMP_SLOT && type != R_GLOB_DAT && type != R_ABS64) {
        fprintf(stderr, "harness: unsupported relocation type %u\n", type); exit(1);
      }
      const char* name = str + sym[si].st_name;
      void* addr = NULL;
      if (sym[si].st_shndx != SHN_UNDEF) addr = base + sym[si].st_value;
      for (size_t k = 0; !addr && k < sizeof(imports) / sizeof(imports[0]); k++)
        if (!strcmp(imports[k].name, name)) addr = imports[k].addr;
      if (!addr) { fprintf(stderr, "harness: unresolved %s\n", name); exit(1); }
      *where = (uint64_t)addr + (type == R_ABS64 ? r[i].r_addend : 0);
    }
  }
  // NAME through the dynamic symbol table (it lies just before the string table in these libraries).
  for (int i = 1;; i++) {
    if ((uint8_t*)&sym[i] >= (uint8_t*)str) break;
    if (!strcmp(str + sym[i].st_name, name) && sym[i].st_shndx != SHN_UNDEF) {
      __builtin___clear_cache((char*)base, (char*)base + span);
      return base + sym[i].st_value;
    }
  }
  fprintf(stderr, "harness: no %s in %s\n", name, path);
  exit(1);
}
#endif

// ---- workloads -------------------------------------------------------------------------------------
static uint32_t lcg = 12345;
static float rnd(float lo, float hi) {
  lcg = lcg * 1664525u + 1013904223u;
  return lo + (hi - lo) * ((lcg >> 8) / 16777216.0f);
}

typedef struct { double sum; uint64_t fnv; } Check;
static void mix(Check* c, const float* p, int n) {
  for (int i = 0; i < n; i++) {
    uint32_t b;
    memcpy(&b, &p[i], 4);
    c->sum += p[i];
    for (int k = 0; k < 4; k++) { c->fnv ^= (b >> (8 * k)) & 0xff; c->fnv *= 1099511628211ull; }
  }
}

#define NCONIC 64
static void conic(long n) {
  static float pts[NCONIC * 6], w[NCONIC], quad[130];
  lcg = 12345;
  for (int i = 0; i < NCONIC * 6; i++) pts[i] = rnd(-500, 500);
  for (int i = 0; i < NCONIC; i++) w[i] = rnd(0.2f, 3.0f);
  FakeFArray src = {K_FARRAY, NCONIC * 6, pts}, dst = {K_FARRAY, 130, quad};
  Check c = {0, 1469598103934665603ull};
  long quads = 0;
  double t0 = now_ns();
  for (long i = 0; i < n; i++) {
    int k = i % NCONIC;
    int q = n_conic(&env, (jobject)&theObj, (jfloatArray)&src, k * 6, (jfloatArray)&dst, w[k], 0.25f);
    quads += q;
    if (i < NCONIC) mix(&c, quad, 2 + 4 * q);
  }
  double t = now_ns() - t0;
  printf("conic calls=%ld ns_per_call=%.1f quads=%ld sum=%.6f fnv=%016llx\n", n, t / n, quads, c.sum,
         (unsigned long long)c.fnv);
}

// PathRef30, as Path.h declares it (native pointer sizes). The library reads it: for a translated arm64
// library its pointers are 64-bit whatever this program's are (wasm32).
#ifdef TRANSLATED
typedef uint64_t lptr;
#define LP(p) ((lptr)(uintptr_t)(p))
#else
typedef void* lptr;
#define LP(p) ((void*)(p))
#endif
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
static void iter(long n) {
  static float points[NVERBS * 6 + 2], weights[NVERBS], out[8];
  static uint8_t verbs[NVERBS];
  static Ref30 ref;
  static lptr skpath[1];
  lcg = 777;
  int np = 0, nw = 0;
  verbs[0] = 0;  // Move
  points[np++] = rnd(-500, 500), points[np++] = rnd(-500, 500);
  for (int i = 1; i < NVERBS; i++) {
    uint8_t v = 1 + (uint8_t)(rnd(0, 3.999f));  // Line, Quadratic, Conic, Cubic
    verbs[i] = v;
    int k = v == 1 ? 1 : v == 4 ? 3 : 2;
    for (int j = 0; j < 2 * k; j++) points[np++] = rnd(-500, 500);
    if (v == 3) weights[nw++] = rnd(0.2f, 3.0f);
  }
  ref = (Ref30){1, 0, 0, 0, 0, LP(points), np / 2, np / 2, LP(verbs), NVERBS, NVERBS, LP(weights), nw, nw, 1};
#ifdef TRACE
  printf("seg 0 input %08x %08x\n", *(uint32_t*)&points[0], *(uint32_t*)&points[1]);
#endif
  skpath[0] = LP(&ref);
  FakePath path = {K_PATH, (jlong)(intptr_t)skpath};
  FakeFArray dst = {K_FARRAY, 8, out};
  Check c = {0, 1469598103934665603ull};
  long segs = 0, calls = 0;
  double t0 = now_ns();
  for (long i = 0; i < n; i++) {
    jlong it = n_create(&env, (jobject)&theObj, (jobject)&path, 1 /* AsQuadratics */, 0.25f);
    calls++;
    while (n_hasnext(&env, (jobject)&theObj, it)) {
      int v = n_next(&env, (jobject)&theObj, it, (jfloatArray)&dst, 0);
      calls += 2;
      segs++;
      if (i == 0) {  // only the floats the verb defines: the rest of the native buffer is uninitialized
        static const int used[] = {2, 4, 6, 6, 8, 0, 0};
        float vf = (float)v;
        mix(&c, &vf, 1);
        mix(&c, out, v >= 0 && v < 7 ? used[v] : 0);
#ifdef TRACE
        // A hash per segment, and the floats themselves for segments TRACE_LO..TRACE_HI.
        uint32_t h = 2166136261u;
        for (int k = 0; k < (v >= 0 && v < 7 ? used[v] : 0); k++) h = (h ^ *(uint32_t*)&out[k]) * 16777619u;
        printf("seg %ld v=%d %08x", segs, v, h);
#if defined(TRACE_LO) && defined(TRACE_HI)
        if (segs >= TRACE_LO && segs <= TRACE_HI)
          for (int k = 0; k < (v >= 0 && v < 7 ? used[v] : 0); k++) printf(" %08x", *(uint32_t*)&out[k]);
#endif
        printf("\n");
#endif
      }
    }
    calls++;
    n_destroy(&env, (jobject)&theObj, it);
    calls++;
  }
  double t = now_ns() - t0;
  printf("iter passes=%ld calls=%ld ns_per_call=%.1f ns_per_pass=%.0f segs_per_pass=%ld sum=%.6f fnv=%016llx\n",
         n, calls, t / calls, t / n, segs / n, c.sum, (unsigned long long)c.fnv);
}

// The input is deterministic bytes; the output (64 bytes of key material) is only reported as a hash.
static void kdf(kdf_fn f, long n, long size) {
  jbyte* in = malloc(size);
  for (long i = 0; i < size; i++) in[i] = (jbyte)(i * 31 + 7);
  jbyte bid[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  FakeBArray cert = {K_FARRAY, (int)size, in}, b = {K_FARRAY, 8, bid};
  Check c = {0, 1469598103934665603ull};
  double t0 = now_ns();
  for (long i = 0; i < n; i++) {
    FakeBArray* r = (FakeBArray*)f(&env, (jobject)&theObj, (jbyteArray)&cert, (jbyteArray)&b, 1);
    if (!r) { fprintf(stderr, "harness: kdf returned null\n"); exit(1); }
    if (i == 0) mix(&c, (const float*)r->data, 16);
  }
  double t = now_ns() - t0;
  printf("kdf calls=%ld size=%ld ns_per_call=%.1f MBps=%.1f fnv=%016llx\n", n, size, t / n,
         2.0 * size * n / (t / 1e9) / 1e6, (unsigned long long)c.fnv);
}

int main(int argc, char** argv) {
  if (argc < 4) { fprintf(stderr, "usage: harness <lib|-> conic|iter|all N | kdf N SIZE\n"); return 2; }
  init_jni();
  if (!strcmp(argv[2], "kdf")) {
    double t0 = now_ns();
    kdf_fn f = (kdf_fn)lib_sym(argv[1], "Java_com_psdk_zip_EpsaKdfNative_deriveV4Native");
    printf("load ns=%.0f\n", now_ns() - t0);
    kdf(f, atol(argv[3]), argc > 4 ? atol(argv[4]) : 1024);
    return 0;
  }
  double t0 = now_ns();
  onload_fn onload = (onload_fn)lib_sym(argv[1], "JNI_OnLoad");
  jint v = onload(&vm, NULL);
  printf("load ns=%.0f onload=%#x jni_calls=%ld\n", now_ns() - t0, v, jni_calls);
  if (!n_conic || !n_create) { fprintf(stderr, "harness: natives not registered\n"); return 1; }
  long n = atol(argv[3]);
  if (!strcmp(argv[2], "conic") || !strcmp(argv[2], "all")) conic(n);
  if (!strcmp(argv[2], "iter") || !strcmp(argv[2], "all")) iter(n / 100 ? n / 100 : 1);
  return 0;
}
