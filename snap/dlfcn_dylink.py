#!/usr/bin/env python3
"""browser-jvm's port/gen_dlfcn.py for a JVM that loads libraries as separate wasm modules.

A static JDK finds the JNI entry points built into it with dlopen(NULL) + dlsym, over the table
gen_dlfcn.py generates. Linked as a MAIN_MODULE (dynamic linking, a JNI library as a SIDE_MODULE),
Emscripten's own dlopen and dlclose are in the program as well (--wrap does not work across dynamic
linking): they stay, and this dlsym answers the program's handle from the same table, and a module's
from Emscripten's dynamic linker.

usage: python3 dlfcn_dylink.py <browser-jvm>/port/gen_dlfcn.py out.c lib1.a ... (build.sh's EMSDK_PYTHON
wrapper, dlfcn-python.sh, calls it in place of gen_dlfcn.py)
"""
import importlib.util
import sys

DLFCN_IMPL = r"""
#define NSYMS (sizeof(SYMS) / sizeof(SYMS[0]))
// musl owns dlerror() and its per-thread state (pthread_exit frees it).
void __dl_seterr(const char*, ...);
// Emscripten's dynamic linker (system/lib/libc/dynlink.c); its dlopen(NULL) is the program's handle,
// as RTLD_DEFAULT is.
void* __dlsym(void* restrict handle, const char* restrict name, void* restrict ra);

static void* builtin(const char* name) {
  size_t lo = 0, hi = NSYMS;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    int c = strcmp(SYMS[mid].name, name);
    if (c == 0) return SYMS[mid].addr;
    if (c < 0) lo = mid + 1; else hi = mid;
  }
  return NULL;
}

// The program's own symbols come from the table (a MAIN_MODULE=2 program exports only what its
// modules import), then from the loaded modules; a module's handle goes to the dynamic linker.
void* dlsym(void* restrict handle, const char* restrict name) {
  static void* self;
  if (self == NULL) self = dlopen(NULL, RTLD_NOW);
  if (handle == self || handle == RTLD_DEFAULT) {
    void* p = builtin(name);
    if (p != NULL) return p;
    handle = RTLD_DEFAULT;
  }
  return __dlsym(handle, name, 0);
}

// Every address the JDK asks about is in the executable (HotSpot derives java.home from this path,
// <java.home>/bin/java). The host sets it as Module.thisProgram, which only the main JS thread has.
int dladdr(const void* addr, Dl_info* info) {
  static char* path;
  if (path == NULL) path = (char*)MAIN_THREAD_EM_ASM_PTR({ return stringToNewUTF8(thisProgram); });
  info->dli_fname = path;
  info->dli_fbase = NULL;
  info->dli_sname = NULL;
  info->dli_saddr = NULL;
  (void)addr;
  return 1;
}
"""

if __name__ == "__main__":
    gen = sys.argv[1]
    spec = importlib.util.spec_from_file_location("gen_dlfcn", gen)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    mod.DLFCN_IMPL = DLFCN_IMPL
    sys.argv = [gen] + sys.argv[2:]
    mod.main()
