// The JIT's C interface, for HotSpot (cpu/zero/jit_zero.cpp): the translator is C++ with the standard
// library, which HotSpot's own sources may not use (no global operator new), so it is built apart and
// linked in (jit/install-hotspot.sh).
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// What the VM has resolved for the bytecode at a bci, compiled in place of the helper (bytecode_jit.hpp).
enum {
  WJIT_STATIC = 1,    // a static field, or a call that only reads one: a: where its holder's mirror is (an oop*), b: offset, t
  WJIT_ELEMENT,       // ldc, resolved: a: where the resolved references are (an oop*), b: the element's offset in them
  WJIT_MIRROR,        // ldc of a class: a: where its mirror is (an oop*)
  WJIT_CLASS,         // checkcast / instanceof: a: the Klass*, b: its super_check_offset, c: 1 when that decides alone
  WJIT_NEW,           // a: the Klass* (initialized, fast to allocate), b: its instances' size in bytes
  WJIT_CALL,          // a: the Method*, or its vtable entry's offset in the receiver's Klass, plus 1
  WJIT_OBJECT_INIT,   // Object.<init> (nothing to do for a class without a finalizer). a: the Method*
  WJIT_GETTER,        // a call that returns a field: c: its offset, t; a: as WJIT_CALL; b: the Method* to expect there
  WJIT_BITS,          // Float.floatToRawIntBits and the like: a reinterpretation
  WJIT_GET_CLASS,     // Object.getClass
  WJIT_INTERFACE,     // invokeinterface, looked up in the cache of WjitCalls: a: what to find there, b: its place's hash
  WJIT_ADAPTER,       // invokedynamic, invokehandle: a: the Method* it calls, with its other arguments and, when c is not
                      // 0, the appendix: element b of the array c points at (an oop*)
  WJIT_LINK,          // a call of a method handle's intrinsic: a: its Method*, b: which (WJIT_INVOKE_BASIC, ...)
  WJIT_COLD           // not resolved yet: it has never run. For a callee in place, which then leaves it to the real call
};
typedef struct { int kind; uint32_t a, b, c; char t; uint32_t m, fn; } WjitInline;  // t: the field descriptor's first character
// m, for a WJIT_CALL: the Method* called, or likely called (a virtual one), that may be compiled in place; or 0
// fn, when the method called is known and compiled already: its index in the function table; or 0

enum { WJIT_INVOKE_BASIC, WJIT_LINK_DIRECT, WJIT_LINK_VIRTUAL };  // linkToStatic and linkToSpecial are alike
enum { WJIT_LOCK_METHOD = 254, WJIT_UNLOCK_METHOD = 255 };        // jit_op's, with the Java bytecodes
enum { WJIT_THREW = 1, WJIT_FULL = 2, WJIT_NULL = 3 };  // `how` a direct call ended, when not as usual
enum { WJIT_COMPACT_FRAME = 1, WJIT_COMPACT_VIRTUAL = 2, WJIT_COMPACT_INTERFACE = 4, WJIT_IN_PLACE_IN_LOOPS = 8, WJIT_ONE_BASE = 16 };

// Calls from compiled code to compiled code without the VM between (bytecode_jit.hpp, CALLS): the method's own
// frame, which its code builds, and where everything is. Offsets and sizes are in bytes, unless called words.
typedef struct {
  int on;                                       // 0: the VM builds the frame and makes the calls
  uint32_t method, cache, mirror, code, entry;  // the frame's constants (mirror: an oop*), and the method's JitEntry
  int param_words, stack_words;
  int stats;                                    // every call through fn_stub, which counts them
  int compact;                                  // WJIT_COMPACT_*: what is a call of the VM's, not code in place
  int extra_size, istate_size, monitor_size;    // the JitFrame's own words, BytecodeInterpreter, BasicObjectLock
  int frame_at;                                 // the JitFrame in the BytecodeInterpreter
  int o_obj;                                    // in the last: its object
  int f_stack, f_max_locals, f_fn;              // in the JitFrame
  int i_locals, i_method, i_mirror, i_self, i_bcp, i_constants, i_oop_temp, i_monitor_base, i_stack_base, i_stack,
      i_stack_limit;                            // in the BytecodeInterpreter
  int t_top_frame, t_stack, t_sp;               // in the JavaThread: its top ZeroFrame, its ZeroStack, that one's sp
  int m_entry, e_fn, e_need;                    // a Method's entry; its table index and the modules it needs
  int a_how, a_parked, a_seen, a_limit;         // in the JitAsync
  int fn_stub, fn_npe, fn_interface;            // table indices: any callee, a null receiver, a miss in the cache
  uint32_t interfaces;                          // the cache: its table of pointers to (klass, a, Method*)
  int interface_mask;
  int is_sync;                                  // the method is synchronized: its lock is the frame's first
  int h_form, h_vmentry, h_method, h_vmtarget, h_vmindex;  // in a MethodHandle, a LambdaForm, a MemberName, a ResolvedMethodName, a MemberName
  int k_vtable, vtable_entry;                   // a Klass's first vtable entry's Method*, and an entry's size
} WjitCalls;

typedef struct WjitMethod {
  const uint8_t* code;  // Java opcodes (the rewriter's fast forms mapped back)
  int code_length, max_locals, is_static;
  const char* descriptor;
  const char* debug_name;  // the function's name in profiles (-Djit.names=true), or null
  // ldc at bci: kind 'I' 'J' 'F' 'D' (value: the bits) or 'A'; 0: not one the JIT loads
  int (*constant)(void* ctx, int bci, char* kind, int64_t* value);
  // the field type or method descriptor of the field or invoke instruction at bci into out; 0: none
  int (*member)(void* ctx, int bci, char* out, int size);
  // The getfield / putfield at bci: 1 and its offset when it is resolved and not volatile (compiled inline).
  int (*field)(void* ctx, int bci, int* offset);
  // What is resolved for the bytecode at bci; 0: nothing the JIT compiles in place (the helper runs it).
  int (*resolved)(void* ctx, int bci, WjitInline* out);
  // The method `m` (WjitInline's) into out: its code, max_locals, is_static, descriptor, and its own ctx for the
  // callbacks above. 0: not one to compile in place. What out points to lives as long as the compilation.
  int (*callee)(void* ctx, uint32_t m, struct WjitMethod* out);
  void* ctx;
  const int* handlers;  // (start, end, handler) triples
  int handler_count;
  uint32_t poll_bit;
  int array_length, base_b, base_c, base_s, base_i, base_j, base_f, base_d, base_a, klass;
  uint32_t bool_array_klass;
  int resume_kind, resume_bci, resume_tos;  // offsets in the JitFrame
  // For the code in place of the helper. card_shift 0: no card table (the helper stores references).
  uint32_t card_base;
  int card_shift, element_klass, secondary_cache, klass_flags, klass_mirror;  // the offsets are in a Klass
  uint32_t finalizer_bit, mark;                // in klass_flags; a new object's mark word
  int thread_tlab_top, thread_tlab_end;        // offsets in the JavaThread; -1: the helper allocates
  WjitCalls calls;
} WjitMethod;

// A module importing env.memory (and env.table, with calls.on) and env.jit_{poll,op,throw,handler,bail,fmod,resume,site_kind,invoke_k}, exporting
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
