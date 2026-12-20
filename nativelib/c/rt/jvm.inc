// Translated libraries in a JVM that is linked once, for every app (ECV_JVM; nativelib/jvm/link.sh). The JVM's own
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

// A whole file; nullptr: it cannot be opened.
static uint8_t *read_file(const std::string &path, size_t &size) {
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return nullptr;
  struct stat s;
  uint8_t *bytes = nullptr;
  if (!fstat(fd, &s) && (bytes = (uint8_t *) malloc(s.st_size + 1))) {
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
  if (!bytes) die("%s: cannot be read", path.c_str());
  size = s.st_size;
  return bytes;
}

// stamp.py's so_hash.
static uint64_t so_hash(const uint8_t *p, size_t size) {
  const size_t padded = (size + 7) & ~(size_t) 7;
  uint64_t h = padded ^ 0x6a09e667f3bcc908ull;
  for (size_t i = 0; i < padded; i += 8) {
    uint64_t w = 0;
    memcpy(&w, p + i, std::min<size_t>(8, size - i));
    h = (h ^ w) * 0x9e3779b97f4a7c15ull;
    h ^= h >> 29;
  }
  return h;
}

// The module's "ecv.so" section (stamp.py): the size and so_hash of the .so it was made from. 0: none.
static const uint8_t *stamp_of(const uint8_t *bytes, size_t size) {
  for (const uint8_t *p = bytes + 8, *end = bytes + size; p < end;) {
    const uint8_t id = *p++;
    const uint32_t len = uleb(p);
    if (len > (size_t) (end - p)) break;
    if (id == 0 && len == 7 + 16 && !memcmp(p, "\6ecv.so", 7)) return p + 7;
    p += len;
  }
  return nullptr;
}

static Opened *open_library(const std::string &path) {
  std::lock_guard<std::recursive_mutex> g(open_lock);
  for (Opened *o : opened)
    if (o->path == path) return o;
  size_t size, so_size;
  uint8_t *bytes = read_file(path + ".wasm", size);
  if (!bytes) return nullptr;
  // The library itself: the module must have been made from it.
  const uint8_t *st = stamp_of(bytes, size);
  if (!st) die("%s.wasm: not stamped with the library it was made from (nativelib/c/stamp.py)", path.c_str());
  uint64_t want[2];
  memcpy(want, st, sizeof want);
  uint8_t *so = read_file(path, so_size);
  if (!so) die("%s.wasm: %s is not there", path.c_str(), path.c_str());
  const uint64_t got = so_hash(so, so_size);
  if (so_size != want[0] || got != want[1]) die("%s.wasm: made from another %s: translate it again", path.c_str(), path.c_str());
  const size_t slash = path.rfind('/');
  // A library in two modules (tools/pieces.cpp): the cold one waits beside the main one until it is needed.
  const std::string cold = path + ".cold.wasm";
  const ecv_desc *d = ecv_module_load_with(bytes, size, path.c_str() + (slash == std::string::npos ? 0 : slash + 1), so, so_size,
                                           access(cold.c_str(), R_OK) ? nullptr : cold.c_str());
  free(so);  // (an image made from it is a copy)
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
