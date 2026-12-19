// The JIT's C interface, for HotSpot (cpu/zero/jit_zero.cpp): the translator is C++ with the standard
// library, which HotSpot's own sources may not use (no global operator new), so it is built apart and
// linked in (jit/install-hotspot.sh).
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  const uint8_t* code;  // Java opcodes (the rewriter's fast forms mapped back)
  int code_length, max_locals, is_static;
  const char* descriptor;
  // ldc at bci: kind 'I' 'J' 'F' 'D' (value: the bits) or 'A'; 0: not one the JIT loads
  int (*constant)(void* ctx, int bci, char* kind, int64_t* value);
  // the field type or method descriptor of the field or invoke instruction at bci into out; 0: none
  int (*member)(void* ctx, int bci, char* out, int size);
  // The getfield / putfield at bci: 1 and its offset when it is resolved and not volatile (compiled inline).
  int (*field)(void* ctx, int bci, int* offset);
  void* ctx;
  const int* handlers;  // (start, end, handler) triples
  int handler_count;
  uint32_t poll_bit;
  int array_length, base_b, base_c, base_s, base_i, base_j, base_f, base_d, base_a, klass;
  uint32_t bool_array_klass;
  int resume_kind, resume_bci, resume_tos;  // offsets in the JitFrame
} WjitMethod;

// A module importing env.memory and env.jit_{poll,op,throw,handler,bail,fmod,resume,site_kind}, exporting
// "f". Its bytes (malloc'd) and their length, the monitor slots its entry must add, and its sites (malloc'd
// (kind, bci, tos_words) triples: bytecode_jit.hpp's Site); nullptr and why when it is not one.
uint8_t* wjit_compile_module(const WjitMethod* m, int* len, int* monitors, int** sites, int* site_count, char* why,
                             int why_size);

// Many of those modules as one (malloc'd; its length in *len): function i goes into the table it imports
// (env.table) at indices[i], by the module's own element segments. Their types and imports are the same
// bytes and their code names only imports, so the code is copied as it is. nullptr when one differs.
uint8_t* wjit_merge_modules(const uint8_t* const* modules, const int* lens, const int* indices, int count, int* len);

#ifdef __cplusplus
}
#endif
