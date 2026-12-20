// Option C runtime: load and call arm64 libraries translated by nativelib/c/lift.sh.
#pragma once
#include <jni.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// What rebias.cpp leaves in a lifted module, under its PREFIX.
typedef struct ecv_desc {
  const char *name;
  uint64_t *base;
  const uint8_t *elf;
  const uint64_t *elf_size, *link;
  const uint64_t *fun_vmas;
  void *const *fun_ptrs;
  const uint64_t *nblocks;
  void *const *block_ptrs;  // [nblocks] -> void *[size]: block addresses
  const uint64_t *const *block_vmas;  // [nblocks] -> uint64_t[size]
  const uint64_t *block_sizes, *block_fn_vmas;
} ecv_desc;

#define ECV_DESC(p) \
  extern uint64_t p##_base; \
  extern const uint8_t p##_elf[]; \
  extern const uint64_t p##_elf_size, p##_link, p##_ecv_fun_vmas[], p##_ecv_block_address_array_size; \
  extern void *const p##_ecv_fun_ptrs[], *const p##_ecv_block_address_ptrs_array[]; \
  extern const uint64_t *const p##_ecv_block_address_vmas_array[]; \
  extern const uint64_t p##_ecv_block_address_size_array[], p##_ecv_block_address_fn_vma_array[]; \
  static const ecv_desc p##_desc = {#p, &p##_base, p##_elf, &p##_elf_size, &p##_link, p##_ecv_fun_vmas, \
                                     p##_ecv_fun_ptrs, &p##_ecv_block_address_array_size, \
                                     p##_ecv_block_address_ptrs_array, p##_ecv_block_address_vmas_array, \
                                     p##_ecv_block_address_size_array, p##_ecv_block_address_fn_vma_array}

typedef struct ecv_lib ecv_lib;

// Built with -DECV_MODULES: a library that is a module of its own (module.sh), from its bytes, which must stay. For ecv_load.
const ecv_desc *ecv_module_load(const uint8_t *bytes, size_t size, const char *name);
// The same, for a module of tools/pieces.cpp: so, the library's .so, from which a module without its ELF (stamp.py --image)
// makes it again (it must stay); cold, the path of its cold module, loaded at the first call of one of its functions; null:
// none.
const ecv_desc *ecv_module_load_with(const uint8_t *bytes, size_t size, const char *name, const uint8_t *so, size_t so_size,
                                     const char *cold);

// Maps the image, applies relocations (imports bound to runtime thunks), runs DT_INIT_ARRAY.
ecv_lib *ecv_load(const ecv_desc *d);
// Address of a defined dynamic symbol (a guest address == a host address), 0 if absent.
uint64_t ecv_sym(ecv_lib *l, const char *name);
// Calls guest code with AAPCS64 arguments: x[0..nx) in X0.., v[0..nv) (raw bits) in V0..; returns X0,
// and V0's low 64 bits in *v0 if not NULL. Re-entrant (a guest -> host -> guest call nests).
uint64_t ecv_call(ecv_lib *l, uint64_t addr, const uint64_t *x, int nx, const uint64_t *v, int nv,
                  uint64_t *v0);
// The same, with the arguments that found no register left: 8 bytes each, in order.
uint64_t ecv_call_stack(ecv_lib *l, uint64_t addr, const uint64_t *x, int nx, const uint64_t *v, int nv,
                        const uint64_t *stack, int ns, uint64_t *v0);

// JNI: the guest-layout JNIEnv / JavaVM (8-byte function table entries) for a host one.
uint64_t ecv_guest_env(JNIEnv *env);
uint64_t ecv_guest_vm(JavaVM *vm);
// JNI_OnLoad of a translated library, if it has one; returns its version (or JNI_VERSION_1_6).
jint ecv_onload(ecv_lib *l, JavaVM *vm);

// A thread whose guest code may change stacks (coroutines, fibers). Threads the guest makes are such.
int ecv_thread_create(pthread_t *t, const pthread_attr_t *attr, void *(*f)(void *), void *arg);

// Hook (tests): called for an instruction with no translation, which is then skipped. Default: the program stops.
extern void (*ecv_untranslated)(uint32_t word);

// Hook: __system_property_get for the guest (default: empty values except ro.build.version.sdk = 30).
extern int (*ecv_property_get)(const char *name, char *value);

#ifdef __cplusplus
}
#endif
