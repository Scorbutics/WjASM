// Java bytecode to a wasm function (docs/jit.md).
//
// The function runs a method in Zero's interpreter frame, which jit_entry (jit/hotspot/jit_zero.cpp) has
// built: (i32 frame, i32 locals, i32 polling_word, i32 stack_base, i32 async) -> i64.
//   frame       the AotFrame, passed back to the helpers
//   locals      the interpreter's locals: slot n at locals - 4n, a long or double at slot n in the 8 bytes
//               at locals - 4(n + 1)
//   stack_base  the expression stack's base: the entry at word depth w at stack_base - 4(w + 1), a long or
//               double at depth w in the 8 bytes at stack_base - 4(w + 2)
//   async       the thread's Asyncify state, as snap.js keeps it: 0, 1 unwinding, 2 rewinding; the word
//               after it is set when compiled code unwinds (the thread parks with compiled frames)
// The result: an int (sign-extended), a float's or double's bits, a long, an oop, or 0 for void. 0 too
// when the code returns with an exception pending, or after a bail-out (the interpreter has finished the
// method then): the caller tells those apart.
//
// Primitive locals and stack entries are wasm locals. REFERENCES ARE NEVER: an oop lives in the frame, in
// its local or expression-stack slot, from the moment it is pushed or stored, so a GC finds and moves every
// one through the interpreter's own oop maps, with no spill code. The helpers get the frame's top of stack
// (tos: the next free word) for that, and read their operands there.
//
// What touches the VM (fields, calls, allocation, casts, ldc of objects, athrow, monitors, aastore) is one
// helper, `op`: it runs that one bytecode on the frame, as the interpreter would. Arrays are inline, and so
// are an instance field's loads and a primitive one's stores, once resolved (`field`): the Serial GC puts
// no barrier on either. So is, once the VM has resolved it (`resolved`, jit_module.h's WjitInline), the
// common case of the rest: a static field, a constant, a class check, an allocation in the thread's
// buffer (arrays too), a reference's store with its card mark, a getter, an uncontended lock (LOCKS, in
// translate_alloc.inc). The uncommon case calls `op`. A resolved call
// goes to `invoke`, which is given the method or the vtable entry: nothing is looked up again. What is
// compiled in are Klass*, Method* and the addresses of oop handles, all of which outlive the method.
//
// A SMALL CALLEE goes in the caller's code, without a frame (`callee`): one that only reads and computes, and
// so do the methods it calls. Its locals and stack are wasm locals, references too: nothing in it can park
// the thread or start a collection. Whatever it cannot do (an exception, a class other than the expected
// one, a bytecode that has never run) abandons it and makes the real call, from the start: as nothing was
// written, that is as if it had not begun, and exceptions, stack traces and snapshots are the real call's.
//
// Exceptions go to one dispatch block, which asks the VM for this method's handler. A bail-out writes the
// whole state to the frame and lets the interpreter finish the method.
//
// SNAPSHOTS. Asyncify unwinds a thread's stack to park it and rewinds it later (snap.js), through the
// functions it instrumented at build time: not this code. So after every helper call (any of them may
// park the thread) the code checks `async`. Unwinding: it writes its state to the frame (locals, stack)
// and what it was doing (the helper, the bci, the top of stack to resume with) to the JitFrame, and
// returns; jit_entry, instrumented, unwinds on. Rewinding: jit_entry calls the function again, which
// sees `async` and calls the same helper, which Asyncify restores; then `resume` has the interpreter
// finish the method from there.
//
// OSR. A loop the interpreter is running moves here at a back-edge: the frame is the interpreter's own, and
// everything the code needs is in it. The function, compiled with that loop's bci (osr_bci), is called with
// `async` 3 (a value Asyncify never has): it sets it to 0, loads the primitive locals and stack entries live
// there and begins at that bci. The normal entry pays nothing for it: the prologue looks at `async` anyway.
//
// CALLS. With `calls.on`, compiled code calls compiled code directly, through the thread's function table, and
// the function builds its own frame, so its parameters are others: (thread, locals, polling_word, method, async).
// The caller leaves the arguments on its stack, which are the callee's first locals. Below the locals the
// function lays out an ordinary interpreter frame, two words larger; the JitFrame lies over it (jit_zero.cpp). Its caller
// takes the frame down, by setting its own as the thread's top one. A callee that is not compiled, or not in this
// thread's table yet, is called the same way, through a function of the VM's with those parameters (fn_stub).
// What is out of the ordinary, the caller sees in the word after the Asyncify state, `how` (WJIT_THREW: an
// exception is pending; WJIT_FULL, WJIT_NULL: no room for the callee's frame, or no receiver, nothing was done and
// the caller throws), so one load tells both. What each method and each call of a virtual or interface method would repeat
// is out of line. A callee that the interpreter finished answers as if it had itself. When a thread parks, each function
// writes its state and returns, whoever called it; when it is rewound, each calls again the one it had called
// (its index is in the JitFrame, its locals are where the arguments were).
#pragma once
#include "jit_module.h"
#include "wasm_writer.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace wjit {

struct Layout {
  int array_length = 8;  // arrayOopDesc::length_offset_in_bytes()
  int base_b = 12, base_c = 12, base_s = 12, base_i = 12, base_j = 16, base_f = 12, base_d = 16, base_a = 12;
  int klass = 4;  // oopDesc::klass_offset_in_bytes(); -1: no inline bastore (the helper masks booleans)
  uint32_t bool_array_klass = 0;
  // the JitFrame's resume fields (jit_zero.cpp): the site that unwound (an index into Translated::sites)
  // and the bci of the exception being dispatched (for a handler lookup)
  int resume_kind = 28, resume_bci = 32, resume_tos = 36;
  // WjitMethod's, the same names
  uint32_t card_base = 0;
  int card_shift = 0, element_klass = 0, secondary_cache = 0, klass_flags = 0, klass_mirror = 0;
  uint32_t finalizer_bit = 0, mark = 0;
  int tlab_top = -1, tlab_end = -1;
  int super_check_offset = 0, locks = 0;
  uint32_t weak_memory = 0;
  int callee_writes = 0;
  int keep_refs = 0;
  int direct_jumps = 0;
};

struct Handler { int start, end, handler; };

// A call that may unwind: which helper (1 op, 2 poll, 3 throw, 4 handler, 5 bail, 6 invoke, 7 a direct call, 8 a synchronized
// method's lock, 9 its unlock, 10 that after a throw), the bci the interpreter
// resumes at (-1: the exception's, in the frame), and its top of stack, in words below stack_base.
struct Site { int kind, bci, tos_words; };

struct MethodIn {
  const uint8_t* code = nullptr;  // as javac wrote it: Java opcodes (operands may be the rewriter's)
  int code_length = 0;
  int max_locals = 0;
  std::string descriptor;
  bool is_static = true;
  bool hot = false;  // WjitMethod's
  // ldc / ldc_w / ldc2_w at bci: kind I, J, F, D (value: the bits) or A (an object: through the helper);
  // false: not one this tier loads
  std::function<bool(int bci, char& kind, int64_t& value)> constant;
  // the field's type or the method's descriptor named by the field or invoke instruction at bci
  std::function<bool(int bci, std::string& descriptor)> member;
  // the getfield or putfield at bci, resolved and not volatile: its offset in the object (false: the helper)
  std::function<bool(int bci, int& offset)> field;
  // what the VM has resolved for the bytecode at bci (false: the helper)
  std::function<bool(int bci, WjitInline& out)> resolved;
  // a method that may be compiled in place of a call to it (WjitInline's m); null: not that one
  std::function<std::shared_ptr<MethodIn>(uint32_t m)> callee;
  std::function<void(uint32_t m)> refused;  // WjitMethod's
  std::vector<Handler> handlers;
  // On-stack replacement: the bci of a back-edge's target where the code may also be entered, in a frame whose
  // interpreter is there (0: only at the method's start). Entered with `async` 3: see OSR above.
  int osr_bci = 0;
  Layout layout;
  uint32_t poll_bit = 1;
  bool fence_on_return = false;  // a constructor of final fields: they are there before the object can be seen elsewhere
  // Imports (their function indices in the module).
  uint32_t poll = 0;     // (frame, bci, tos) -> i32: 0 when an exception is now pending
  uint32_t op = 0;       // (frame, bci, opcode, tos) -> i32: 1 done, 0 exception pending, 2 bail out
  uint32_t throw_ = 0;   // (frame, bci, kind, a, b, tos) -> (): 0 NPE, 1 AIOOBE (index a, length b), 2 / by zero (a: long)
  uint32_t handler = 0;  // (frame, bci) -> i32: the handler's bci (the exception at depth 0), or -1
  uint32_t bail = 0;     // (frame, bci, tos) -> (): the interpreter finishes the method from bci
  uint32_t fmod = 0;     // (f64, f64) -> f64
  uint32_t resume = 0;   // (frame, the helper's result) -> (): the interpreter finishes the method (rewound)
  uint32_t invoke = 0;   // (frame, bci, WjitInline's a, the receiver (1: a static method), tos) -> i32: as op
  uint32_t vm_leaf = 0;     // (frame, WJIT_LEAF_..., a, b) -> i32: jit_module.h; it neither parks nor throws
  // The types of the functions called through the table: 6 ints to an int (the leaves), and those of one, two and
  // three doubles. As few as will do: every module has them, used or not (wjit_merge_modules).
  uint32_t leaf = 0, math1 = 0, math2 = 0, math3 = 0;
  WjitCalls calls = {};
  uint32_t fn_type = 0;  // with calls.on: a compiled function's type
  uint32_t site_kind = 0;  // (frame) -> i32: the kind of the site that unwound (from the method's table)
};

struct Translated {
  bool ok = false;
  std::string why;              // when !ok: what stopped it, with the bci
  FuncType type;
  std::vector<ValType> locals;  // beyond the parameters
  Bytes body;                   // ends with `end`
  int monitors = 0;             // monitor slots the entry must add (one per monitorenter)
  std::vector<Site> sites;      // the calls that may unwind, by index
};

Translated translate(const MethodIn& m);

}  // namespace wjit
