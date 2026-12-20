// Translated libraries in a JVM that is linked once, for every app (ECV_JVM; nativelib/jvm/link.sh loader). The JVM's own
// way of loading a library is kept: System.loadLibrary finds lib<name>.so on java.library.path and calls dlopen, which here
// loads its translation, the module lib<name>.so.wasm beside it (module.sh), after the ones it needs.
// A native method's address is the arm64 function's own, in the library's image. The JVM makes every native call through
// ffi_call, with the types of the arguments: __wrap_ffi_call knows such an address and passes them as arm64 does (AAPCS64).
#include <dlfcn.h>
#include <ffi.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
// The program's own: link.sh renames them, to put these before them.
void *ecv_next_dlopen(const char *, int);
void *ecv_next_dlsym(void *, const char *);
int ecv_next_dlclose(void *);
void ecv_next_ffi_call(ffi_cif *, void (*)(void), void *, void **);
void __dl_seterr(const char *, ...);
}

struct Opened {
  std::string path;
  ecv_lib *lib;
};
LASTING static std::vector<Opened *> opened;
LASTING static std::recursive_mutex open_lock;  // a library's static initialisers may load another

// DT_NEEDED, from the library's image.
static std::vector<std::string> needs(const ecv_desc *d) {
  std::vector<std::string> names;
  const uint8_t *elf = d->elf;
  auto *eh = (const Ehdr *) elf;
  auto *sh = (const Shdr *) (elf + eh->shoff);
  for (int i = 0; i < eh->shnum; i++) {
    if (sh[i].type != 6) continue;  // SHT_DYNAMIC
    const char *strs = (const char *) elf + sh[sh[i].link].offset;
    for (auto *e = (const uint64_t *) (elf + sh[i].offset); e[0]; e += 2)
      if (e[0] == 1) names.push_back(strs + e[1]);
  }
  return names;
}

static Opened *open_library(const std::string &path) {
  std::lock_guard<std::recursive_mutex> g(open_lock);
  for (Opened *o : opened)
    if (o->path == path) return o;
  const int fd = open((path + ".wasm").c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return nullptr;
  struct stat s;
  uint8_t *bytes = nullptr;
  if (!fstat(fd, &s) && (bytes = (uint8_t *) malloc(s.st_size))) {
    for (off_t at = 0; at < s.st_size;) {
      const ssize_t n = read(fd, bytes + at, s.st_size - at);
      if (n <= 0) {
        free(bytes), bytes = nullptr;
        break;
      }
      at += n;
    }
  }
  close(fd);
  if (!bytes) die("%s.wasm: cannot be read", path.c_str());
  const size_t slash = path.rfind('/');
  const ecv_desc *d = ecv_module_load(bytes, s.st_size, path.c_str() + (slash == std::string::npos ? 0 : slash + 1));
  for (const std::string &n : needs(d))
    if (n.find('/') == std::string::npos) open_library(path.substr(0, slash == std::string::npos ? 0 : slash + 1) + n);  // else the system's
  auto *o = new Opened{path, ecv_load(d)};
  opened.push_back(o);
  return o;
}
static Opened *opened_as(void *handle) {
  std::lock_guard<std::recursive_mutex> g(open_lock);
  for (Opened *o : opened)
    if (o == handle) return o;
  return nullptr;
}

// The JVM calls JNI_OnLoad itself, as a host function, on the thread that has just looked it up.
static thread_local ecv_lib *loading;
static jint host_onload(JavaVM *vm, void *) { return ecv_onload(loading, vm); }

extern "C" void *dlopen(const char *file, int mode) {
  if (file) {
    if (Opened *o = open_library(file)) return o;
    if (access(file, F_OK) == 0) {
      __dl_seterr("%s: no translation of it (%s.wasm)", file, file);
      return nullptr;
    }
  }
  return ecv_next_dlopen(file, mode);
}
extern "C" void *dlsym(void *handle, const char *name) {
  Opened *o = opened_as(handle);
  if (!o) return ecv_next_dlsym(handle, name);
  if (!strcmp(name, "JNI_OnLoad")) {
    loading = o->lib;
    return (void *) host_onload;
  }
  const uint64_t a = strcmp(name, "JNI_OnUnload") ? ecv_sym(o->lib, name) : 0;  // a library stays
  if (!a) __dl_seterr("%s: no symbol %s", o->path.c_str(), name);
  return (void *) (uintptr_t) a;
}
extern "C" int dlclose(void *handle) { return opened_as(handle) ? 0 : ecv_next_dlclose(handle); }

// A host function is an index in the table, below any address malloc gives: the program's static data is larger.
static const uint64_t TABLE_END = 1 << 20;

extern "C" void __wrap_ffi_call(ffi_cif *cif, void (*fn)(void), void *result, void **args) {
  const uint64_t addr = (uintptr_t) fn;
  ecv_lib *l = addr < TABLE_END ? nullptr : lib_of(addr);
  if (!l) {
    ecv_next_ffi_call(cif, fn, result, args);
    return;
  }
  uint64_t x[8], v[8], none = 0;
  uint64_t *stack = cif->nargs > 8 ? (uint64_t *) alloca(8 * cif->nargs) : &none;
  int nx = 0, nv = 0, ns = 0;
  for (unsigned i = 0; i < cif->nargs; i++) {
    uint64_t a = 0;
    bool real = false;
    switch (cif->arg_types[i]->type) {
      case FFI_TYPE_FLOAT: real = true; memcpy(&a, args[i], 4); break;
      case FFI_TYPE_DOUBLE: real = true; memcpy(&a, args[i], 8); break;
      case FFI_TYPE_SINT64: case FFI_TYPE_UINT64: memcpy(&a, args[i], 8); break;
      case FFI_TYPE_POINTER: a = *(uint32_t *) args[i]; break;
      case FFI_TYPE_INT: case FFI_TYPE_SINT32: a = (int64_t) *(int32_t *) args[i]; break;
      case FFI_TYPE_UINT32: a = *(uint32_t *) args[i]; break;
      case FFI_TYPE_UINT8: a = *(uint8_t *) args[i]; break;
      case FFI_TYPE_SINT8: a = (int64_t) *(int8_t *) args[i]; break;
      case FFI_TYPE_UINT16: a = *(uint16_t *) args[i]; break;
      case FFI_TYPE_SINT16: a = (int64_t) *(int16_t *) args[i]; break;
      default: die("%s+0x%llx: a native method with an argument of type %d", l->d->name, (unsigned long long) (addr - l->base), cif->arg_types[i]->type);
    }
    if (!i) a = ecv_guest_env((JNIEnv *) (uintptr_t) a);
    if (real ? nv < 8 : nx < 8) (real ? v[nv++] : x[nx++]) = a;
    else stack[ns++] = a;  // each in 8 bytes, in order
  }
  uint64_t v0 = 0;
  const uint64_t r = ecv_call_stack(l, addr, x, nx, v, nv, stack, ns, &v0);
  if (!result) return;
  switch (cif->rtype->type) {
    case FFI_TYPE_VOID: break;
    case FFI_TYPE_FLOAT: memcpy(result, &v0, 4); break;
    case FFI_TYPE_DOUBLE: memcpy(result, &v0, 8); break;
    case FFI_TYPE_SINT64: case FFI_TYPE_UINT64: memcpy(result, &r, 8); break;
    case FFI_TYPE_UINT8: *(uint32_t *) result = (uint8_t) r; break;
    case FFI_TYPE_SINT8: *(int32_t *) result = (int8_t) r; break;
    case FFI_TYPE_UINT16: *(uint32_t *) result = (uint16_t) r; break;
    case FFI_TYPE_SINT16: *(int32_t *) result = (int16_t) r; break;
    default: *(uint32_t *) result = (uint32_t) r;
  }
}
