/*
 * See jit_zero.hpp and WjASM's docs/jit.md. Milestone 4: every method but native, abstract and
 * synchronized ones, compiled to wasm, in every thread's table. The code keeps references in the frame
 * (bytecode_jit.hpp); what touches the VM is jit_op, which runs one bytecode on the frame as the
 * interpreter does.
 */

#include "aot_zero.hpp"
#include "jit_zero.hpp"
#include "jit_module.h"
#include "jit_leaf.h"
#include "classfile/javaClasses.inline.hpp"
#include "classfile/vmClasses.hpp"
#include "classfile/vmIntrinsics.hpp"
#include "gc/shared/cardTable.hpp"
#include "gc/shared/cardTableBarrierSet.hpp"
#include "gc/shared/gc_globals.hpp"
#include "interpreter/bytecode.hpp"
#include "interpreter/bytecodeStream.hpp"
#include "memory/resourceArea.hpp"
#include "memory/universe.hpp"
#include "oops/constantPool.hpp"
#include "oops/fieldStreams.inline.hpp"
#include "oops/klassVtable.hpp"
#include "oops/objArrayKlass.hpp"
#include "oops/objArrayOop.inline.hpp"
#include "prims/jvmtiEnvBase.hpp"
#include "runtime/arguments.hpp"
#include "runtime/atomicAccess.hpp"
#include "runtime/lockStack.inline.hpp"
#include "runtime/safepoint.hpp"
#include "runtime/safepointMechanism.hpp"
#include "runtime/synchronizer.hpp"

#include <emscripten.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// jit/jit_install.js: run on the calling thread, against its own instance and table.
extern "C" {
int jit_instantiate(const uint8_t* bytes, int len, int index);
int jit_instantiate_merged(const uint8_t* bytes, int len, int count, int top, int kept);
int jit_instance_seen();
int jit_code_browser_limit();
int jit_table_size();
}

#include "jit_order.inline.hpp"

// -Djit.stats=true: what compiled code asks of the VM (jit_op's bytecodes, its callees by kind), over all
// threads and not exact (plain increments). jit_stats_text prints them.
static bool jit_stats = false;
enum { CALLEE_COMPILED, CALLEE_NATIVE, CALLEE_SYNCHRONIZED, CALLEE_OTHER, CALLEE_KINDS };
static unsigned jit_op_counts[256], jit_callees[CALLEE_KINDS], jit_direct_calls;
static void jit_hit(Method* m);

// The frame the compiled code gets: the AOT tier's, whether the interpreter finished the method, and
// what to resume with when Asyncify unwound the code (bytecode_jit.hpp, SNAPSHOTS).
// code: the method's first bytecode, for the bcp a call leaves in the frame. bailed: 0, 1 once the interpreter
// has the method, or JIT_OSR while its frame is the interpreter's (jit_osr). running: the code.
// A direct call (jit_calls.inline.hpp) that unwound: `called`, the table index of what it had called; its result
// comes back in resume_exc_bci and it.
// In the frame compiled code builds (jit_direct), it lies over the BytecodeInterpreter's last fields and the ZeroFrame, and adds
// two words, resume_exc_bci and called: what follows is not there then (jit_built_frame).
struct JitFrame {
  AotFrame f; int resume_site; int bcp_advance; intptr_t zero_frame[2];
  int resume_exc_bci; int called;
  int bailed; struct JitEntry* running; address code;
};
enum { JIT_OSR = 2 };
static inline bool jit_built_frame(AotFrame* f);  // compiled code's own, of a direct call
static const int jit_extra_words = (int) ((offset_of(JitFrame, bailed) - offset_of(JitFrame, resume_exc_bci)) / wordSize);
static bool jit_lazy = true;  // -Djit.lazy=false: compiled code writes all of its frame
// First in whatever compiled code calls that uses its frame, or lets others: the stack's walkers are all behind one.
static NOINLINE void jit_complete(AotFrame* f);
static AotFrame* jit_frame_of(ZeroFrame* zf);
static void jit_stack_again(JavaThread* thread);
static inline void jit_ready(AotFrame* f) { if ((*(uintptr_t*) &f->method & 1) != 0) jit_complete(f); }
typedef jlong (*JitFn)(AotFrame* frame, intptr_t* locals, volatile uintptr_t* polling_word, intptr_t* stack_base, int* async);
// A compiled method's entry: what Zero calls (jit_entry, given the entry itself as second argument), the
// compiled function's table index, its result's descriptor character, its monitor slots, and its frame:
// the sizes, and what the frame names, which never changes once the method is linked (each is otherwise a
// walk through the Method, its ConstMethod, the constant pool and the holder, at every call).
struct JitEntry {
  ZeroEntry zero; JitFn fn; char ret; int monitors; int* sites;
  int extra_locals, max_locals, verifier_stack;
  int stack_words, all_words;  // the expression stack; the whole frame with it and the extra locals
  ConstantPoolCache* cache; oop* mirror; address code;
  int osr_bci; JitEntry* volatile osr_next;  // the loop this code may also be entered at (0: none), and the next code (jit_policy)
  int params;                  // the arguments' words
  Method* method; bool receiver, sync;
};
static const int* jit_sites_of(AotFrame* f);
static int jit_entry(Method* m, intptr_t base, JavaThread* thread);
static inline int jit_run(Method* m, JitEntry* e, JavaThread* thread);
static void jit_put_result(JitFrame* jf, int bci, intptr_t* tos);
static int jit_method_lock(AotFrame& f, int bci, bool lock);

// This thread's Asyncify state, written by snap.js (0, 1 unwinding, 2 rewinding), and whether compiled
// code unwound on it (it parked with compiled frames: they must be in its table before it rewinds).
// how: how a direct call ended, read with the state (WJIT_THREW, ...); seen: how many modules this thread has
// instantiated; limit: the lowest a frame may reach in its Zero stack.
struct alignas(8) JitAsync { int state; int how; int parked; volatile int seen; intptr_t* limit; };
static THREAD_LOCAL JitAsync jit_async = {0, 0, 0, 0, nullptr};
static bool jit_direct = true;  // -Djit.direct=false: the VM makes every call from compiled code
extern "C" EMSCRIPTEN_KEEPALIVE int* jit_async_addr() { return &jit_async.state; }

// ---------------------------------------------------------------------------------------------
// What the compiled code imports (env.jit_*): exported by name. tos: the frame's next free stack word,
// the operands above it, as the interpreter's at bci.

extern "C" EMSCRIPTEN_KEEPALIVE int jit_poll(AotFrame* f, int bci, intptr_t* tos) { jit_ready(f); return aot_poll(*f, bci, tos) ? 1 : 0; }

extern "C" EMSCRIPTEN_KEEPALIVE double jit_fmod(double a, double b) { return fmod(a, b); }

static inline void jit_top_again(AotFrame* f);
extern "C" EMSCRIPTEN_KEEPALIVE void jit_throw(AotFrame* f, int bci, int kind, int a, int b, intptr_t* tos) {
  jit_ready(f);
  intptr_t* top = f->istate->stack();
  f->istate->set_stack(tos);
  switch (kind) {
    case 0: aot_throw_npe(*f, bci); break;
    case 1: aot_throw_aioobe(*f, bci, a, b); break;
    case 4: {  // a direct call ended: threw, or has no frame
      int how = jit_async.how;
      jit_async.how = 0;
      jit_top_again(f);
      f->istate->set_stack(top);
      if (how == WJIT_FULL) ZeroStack::handle_overflow(f->thread);
      else if (how == WJIT_NULL) aot_throw_npe(*f, bci);
      break;
    }
    default: aot_throw_div0(*f, bci, a != 0); break;
  }
}

// The handler for the pending exception at bci, with the exception at stack depth 0; or -1.
extern "C" EMSCRIPTEN_KEEPALIVE int jit_handler(AotFrame* f, int bci) {
  jit_ready(f);
  oop ex = nullptr;
  int h = aot_handler(*f, bci, &ex);
  if (h < 0) return -1;
  intptr_t* base = f->istate->stack_base();
  base[-1] = (intptr_t) cast_from_oop<void*>(ex);
  f->istate->set_stack(base - 2);
  return h;
}

// A frame that is the interpreter's own (jit_osr) goes back to it: that loop is waiting for this code to return.
static bool jit_give_back(JitFrame* jf, int bci, intptr_t* tos, BytecodeInterpreter::messages msg) {
  if (jf->bailed != JIT_OSR) return false;
  aot_set_bci(jf->f, bci);
  jf->f.istate->set_stack(tos);
  jf->f.istate->set_msg(msg);
  jf->bailed = 1;
  return true;
}

extern "C" EMSCRIPTEN_KEEPALIVE void jit_bail(AotFrame* f, int bci, intptr_t* tos) {
  jit_ready(f);
  JavaThread* thread = f->thread;
  bool built = jit_built_frame(f);
  if (!built) {
    if (jit_give_back((JitFrame*) f, bci, tos, BytecodeInterpreter::deopt_resume2)) return;
    ((JitFrame*) f)->bailed = 1;
  }
  aot_bail(*f, bci, tos);
  if (built) jit_stack_again(thread);
  if (built && thread->has_pending_exception()) jit_async.how = WJIT_THREW;
}

// An exception leaves a rewound frame: with its monitors, as `threw` in compiled code. Those of a frame the VM made
// are jit_run's or the interpreter's to let go of.
static void jit_leave(AotFrame* f, int bci) {
  if (!jit_built_frame(f)) return;
  f->istate->set_stack(f->istate->stack_base() - 1);
  jit_method_lock(*f, bci, false);
}

// The interpreter finishes the method from bci: deopt_resume2 runs the bytecode there, deopt_resume the
// one after it (the one at bci is done). An exception pending is this method's handler's, or the caller's.
static void jit_interpret(JitFrame* jf, int bci, intptr_t* tos, bool after) {
  AotFrame& f = jf->f;
  if (f.thread->has_pending_exception()) {
    int h = jit_handler(&f, bci);
    if (h < 0) { jit_leave(&f, bci); return; }  // fn returns, jit_entry finds the exception pending
    bci = h;
    tos = f.istate->stack();
    after = false;
  }
  BytecodeInterpreter::messages msg = after ? BytecodeInterpreter::deopt_resume : BytecodeInterpreter::deopt_resume2;
  if (!jit_built_frame(&f)) {
    if (jit_give_back(jf, bci, tos, msg)) return;
    jf->bailed = 1;
  }
  aot_set_bci(f, bci);
  f.istate->set_stack(tos);
  f.istate->set_msg(msg);
  ZeroInterpreter::main_loop(0, f.thread);
}

// Rewound into compiled code: the helper it had called is done (r: its result); the rest is the
// interpreter's.
// The site that unwound (bytecode_jit.hpp's Site): its kind, for the code being rewound (a leaf: safe
// to call while Asyncify rewinds).
extern "C" EMSCRIPTEN_KEEPALIVE int jit_site_kind(AotFrame* f) {
  return jit_sites_of(f)[3 * ((JitFrame*) f)->resume_site];
}

static bool jit_two_words(BasicType t) { return t == T_LONG || t == T_DOUBLE; }

static void jit_resume_at(AotFrame* f, int r) {
  JitFrame* jf = (JitFrame*) f;
  const int* site = jit_sites_of(f) + 3 * jf->resume_site;
  int bci = site[1] < 0 ? jf->resume_exc_bci : site[1];
  intptr_t* tos = f->istate->stack_base() - site[2];
  switch (site[0]) {
    case 1:  // op: done (1), threw (0), or a monitorenter with no free slot (2: run it again)
      if (r == 2) jit_interpret(jf, bci, tos - 1, false);
      else jit_interpret(jf, bci, tos, true);
      break;
    case 6: jit_interpret(jf, bci, tos, true); break;  // invoke: done or threw
    case 7:  // a direct call: done, its result where its arguments were, or threw
      if (!f->thread->has_pending_exception()) jit_put_result(jf, bci, tos);
      jit_interpret(jf, bci, tos, true);
      break;
    case 8: if (r != 0) jit_interpret(jf, bci, tos, false); break;  // locked: the method is still to run
    case 9:  // unlocked: the result is on the stack, and compiled code takes it from where the arguments were
      if (jit_two_words(f->method->result_type())) memcpy(f->locals - 1, tos + 1, 8); else f->locals[0] = tos[1];
      break;
    case 10: break;
    case 2: jit_interpret(jf, bci, tos, false); break;  // poll: at the branch's target
    case 3: jit_interpret(jf, bci, tos, false); break;  // throw: pending
    case 4:  // handler: found (r, the exception on the stack) or not (pending, the caller's)
      if (r >= 0) jit_interpret(jf, r, f->istate->stack(), false);
      else jit_leave(f, bci);
      break;
    default: break;  // bail: the interpreter has finished
  }
}

extern "C" EMSCRIPTEN_KEEPALIVE void jit_resume(AotFrame* f, int r) {
  JavaThread* thread = f->thread;
  jit_async.how = 0;
  bool built = jit_built_frame(f);
  if (built) jit_top_again(f);
  jit_resume_at(f, r);
  if (built) jit_stack_again(thread);
  if (built && thread->has_pending_exception()) jit_async.how = WJIT_THREW;
}

static int jit_field(AotFrame& f, int bci, Bytecodes::Code code, intptr_t* top) {
  ResolvedFieldEntry* e = aot_field_fast(f, bci, code);
  if (e == nullptr && (e = aot_field_slow(f, bci, code)) == nullptr) return 0;
  bool is_static = code == Bytecodes::_getstatic || code == Bytecodes::_putstatic;
  TosState t = (TosState) e->tos_state();
  if (code == Bytecodes::_getfield || code == Bytecodes::_getstatic) {
    oop obj;
    intptr_t* p = top;  // where the value goes: the next free word, once the receiver is popped
    if (is_static) obj = aot_static_base(e);
    else {
      obj = cast_to_oop((void*) top[1]);
      if (obj == nullptr) { aot_throw_npe(f, bci); return 0; }
      p = top + 1;
    }
    switch (t) {
      case btos: aot_put_int(p, AOT_GET(byte, obj, e)); break;
      case ztos: aot_put_int(p, AOT_GET(bool, obj, e)); break;
      case ctos: aot_put_int(p, AOT_GET(char, obj, e)); break;
      case stos: aot_put_int(p, AOT_GET(short, obj, e)); break;
      case itos: aot_put_int(p, AOT_GET(int, obj, e)); break;
      case ftos: { jfloat v = AOT_GET(float, obj, e); *(jfloat*) p = v; break; }
      case ltos: aot_put_long(p, AOT_GET(long, obj, e)); break;
      case dtos: { jdouble v = AOT_GET(double, obj, e); memcpy(p - 1, &v, 8); break; }
      default: aot_put_oop(p, aot_get_oop(obj, e)); break;
    }
    return 1;
  }
  int words = (t == ltos || t == dtos) ? 2 : 1;
  oop obj;
  if (is_static) obj = aot_static_base(e);
  else {
    obj = cast_to_oop((void*) top[1 + words]);
    if (obj == nullptr) { aot_throw_npe(f, bci); return 0; }
  }
  intptr_t* v = top + 1;
  switch (t) {
    case btos: AOT_PUT(byte, obj, e, (jbyte) *(jint*) v); break;
    case ztos: AOT_PUT(bool, obj, e, (jboolean) (*(jint*) v & 1)); break;
    case ctos: AOT_PUT(char, obj, e, (jchar) *(jint*) v); break;
    case stos: AOT_PUT(short, obj, e, (jshort) *(jint*) v); break;
    case itos: AOT_PUT(int, obj, e, *(jint*) v); break;
    case ftos: AOT_PUT(float, obj, e, *(jfloat*) v); break;
    case ltos: AOT_PUT(long, obj, e, aot_load_long(v)); break;
    case dtos: AOT_PUT(double, obj, e, aot_load_double(v)); break;
    default: aot_put_oop_field(obj, e, cast_to_oop((void*) *v)); break;
  }
  return 1;
}

#include "jit_alloc.inline.hpp"
#include "jit_calls.inline.hpp"

// One bytecode on the frame: 1 done, 0 an exception is pending, 2 bail out (the state is unchanged).
extern "C" EMSCRIPTEN_KEEPALIVE int jit_op(AotFrame* fp, int bci, int op, intptr_t* top) {
  jit_ready(fp);
  AotFrame& f = *fp;
  f.istate->set_stack(top);  // the frame as the interpreter's at bci, for whatever the VM looks at
  if (jit_stats) jit_op_counts[op & 255]++;
  address pc = f.method->code_base() + bci;
  switch (op) {
    case Bytecodes::_getfield: case Bytecodes::_putfield: case Bytecodes::_getstatic: case Bytecodes::_putstatic:
      return jit_field(f, bci, (Bytecodes::Code) op, top);
    case Bytecodes::_invokevirtual: case Bytecodes::_invokespecial: case Bytecodes::_invokestatic:
    case Bytecodes::_invokeinterface: case Bytecodes::_invokedynamic:
      return jit_invoke(f, bci, op, top);
    case Bytecodes::_new: case Bytecodes::_newarray: case Bytecodes::_anewarray: case Bytecodes::_multianewarray:
      return jit_allocate(f, bci, op, pc, top);
    case Bytecodes::_checkcast: case Bytecodes::_instanceof: {
      oop o = cast_to_oop((void*) top[1]);
      bool is_cast = op == Bytecodes::_checkcast;
      if (o == nullptr) { if (!is_cast) aot_put_int(top + 1, 0); return 1; }
      int index = Bytes::get_Java_u2(pc + 1);
      Klass* k = aot_klass_fast(f, index);
      if (k == nullptr) {
        if ((k = aot_klass_slow(f, bci, index)) == nullptr) return 0;
        o = cast_to_oop((void*) top[1]);  // may have moved
      }
      bool is = aot_is_subtype(o, k);
      if (is) jit_found_super(o->klass(), k);
      if (is_cast) {
        if (!is) { aot_throw_cce(f, bci, o->klass(), k); return 0; }
      } else {
        aot_put_int(top + 1, is ? 1 : 0);
      }
      return 1;
    }
    case Bytecodes::_ldc: case Bytecodes::_ldc_w: {
      oop r = aot_ldc_fast(f, bci);
      if (r == nullptr) {
        r = aot_ldc_slow(f, bci);
        if (f.thread->has_pending_exception()) return 0;
      }
      aot_put_oop(top, r);
      return 1;
    }
    case Bytecodes::_athrow: {
      oop ex = cast_to_oop((void*) top[1]);
      if (ex == nullptr) aot_throw_npe(f, bci);
      else aot_athrow(f, ex);
      return 0;
    }
    case WJIT_LOCK_METHOD: case WJIT_UNLOCK_METHOD: return jit_method_lock(f, bci, op == WJIT_LOCK_METHOD);
    case Bytecodes::_monitorenter: case Bytecodes::_monitorexit: return jit_monitor(f, bci, op, top);
    case Bytecodes::_aastore: {
      oop arr = cast_to_oop((void*) top[3]);
      jint index = *(jint*) &top[2];
      oop v = cast_to_oop((void*) top[1]);
      if (arr == nullptr) { aot_throw_npe(f, bci); return 0; }
      if (!aot_index_ok(arr, index)) { aot_throw_aioobe(f, bci, index, aot_array_length(arr)); return 0; }
      if (!aot_store_check(arr, v)) { aot_throw_ase(f, bci); return 0; }
      if (v != nullptr) jit_found_super(v->klass(), ObjArrayKlass::cast(arr->klass())->element_klass());
      ((objArrayOop) arr)->obj_at_put(index, v);
      return 1;
    }
    default:
      return 2;
  }
}

// ---------------------------------------------------------------------------------------------
// Every thread's table: the installed modules, in memory, append-only; each thread instantiates the
// ones it has not yet, in order, at the same indices, before it enters compiled code.

struct JitBatch { uint8_t* bytes; int len; int index; };
static const int jit_max_batches = 1 << 17;
static JitBatch* jit_batches = nullptr;
static volatile int jit_published = 0;
static pthread_mutex_t jit_lock = PTHREAD_MUTEX_INITIALIZER;
#define jit_seen jit_async.seen

// A thread far behind (a new one; every one of a restored snapshot) takes the modules many at a time: a
// group of them merged into one, made once by the first thread that needs it and kept, in memory like
// the rest. Groups follow one another from batch 0; what follows the last one is taken one by one.
struct JitGroup { uint8_t* bytes; int len; int start, end; int top; };
static const int jit_group_min = 64;
static JitGroup jit_groups[jit_max_batches / jit_group_min + 1];
static volatile int jit_group_count = 0;
static volatile int jit_grouping = 0;  // 1: a thread is making one; -1: never again (modules differ)

static void jit_make_group(int start, int end) {
  int n = end - start;
  const uint8_t** modules = (const uint8_t**) malloc(n * sizeof(uint8_t*));
  int* lens = (int*) malloc(n * sizeof(int));
  int* indices = (int*) malloc(n * sizeof(int));
  JitGroup g = { nullptr, 0, start, end, 0 };
  if (modules != nullptr && lens != nullptr && indices != nullptr) {
    for (int i = 0; i < n; i++) {
      const JitBatch& b = jit_batches[start + i];
      modules[i] = b.bytes; lens[i] = b.len; indices[i] = b.index;
      if (b.index >= g.top) g.top = b.index + 1;
    }
    g.bytes = wjit_merge_modules(modules, lens, indices, n, &g.len);
  }
  free(modules); free(lens); free(indices);
  if (g.bytes == nullptr) { AtomicAccess::release_store(&jit_grouping, -1); return; }
  int k = jit_group_count;
  jit_groups[k] = g;
  AtomicAccess::release_store(&jit_group_count, k + 1);
  AtomicAccess::release_store(&jit_grouping, 0);
}

// The engine's room for machine code (Firefox's is limited: jit_code_browser_limit in jit_install.js). At the limit, or
// once the engine refuses a module, no more methods are compiled: what is compiled runs on, the rest is interpreted.
// A thread the engine refused what others have compiled (jit_refused) interprets those methods.
struct JitCode { volatile int used_kb, limit_kb; };
static JitCode jit_code = { 0, 0 };
static volatile int jit_full = 0;
static bool jit_log = false;
static int jit_code_option = -1;
// A restored snapshot's program, before its threads run: no code is compiled here yet, and this browser has its own limit.
extern "C" EMSCRIPTEN_KEEPALIVE void jit_code_restored(int browser_limit) {
  jit_code.used_kb = 0;
  jit_code.limit_kb = (jit_code_option >= 0 ? jit_code_option : browser_limit) << 10;
}
static THREAD_LOCAL bool jit_refused = false;
extern volatile int jit_trigger;
extern "C" EMSCRIPTEN_KEEPALIVE int* jit_code_addr() { return (int*) &jit_code; }

static NOINLINE void jit_stop_compiling(const char* why) {
  if (AtomicAccess::xchg(&jit_full, 1)) return;
  if (jit_trigger != INT_MIN) jit_trigger = INT_MAX;  // INT_MIN: every entry is counted (jit_settings)
  fprintf(stderr, "[jit] no more methods are compiled: %s (%d MB of code, %d modules)\n", why, jit_code.used_kb >> 10, jit_published);
}

// The modules from jit_seen on, as one: the most whose number is a power of 2 that jit_seen is a multiple of. A module
// takes two pages of 64 KB in Firefox however small it is, and a thread that was busy, or asleep, is many behind.
// Aligned, so that threads behind by different numbers still make mostly the same bytes, which V8 compiles
// once for all of them. Not kept. How many it took; 0: refused; 1 is the module itself.
static int jit_take_block(int n) {
  int count = 1;
  while (count < jit_group_min && (jit_seen & (2 * count - 1)) == 0 && jit_seen + 2 * count <= n) count *= 2;
  if (count > 1 && AtomicAccess::load_acquire(&jit_grouping) >= 0) {
    const uint8_t* modules[jit_group_min];
    int lens[jit_group_min], indices[jit_group_min], top = 0, len = 0;
    for (int i = 0; i < count; i++) {
      const JitBatch& b = jit_batches[jit_seen + i];
      modules[i] = b.bytes; lens[i] = b.len; indices[i] = b.index;
      if (b.index >= top) top = b.index + 1;
    }
    uint8_t* bytes = wjit_merge_modules(modules, lens, indices, count, &len);
    if (bytes != nullptr) {
      int ok = jit_instantiate_merged(bytes, len, count, top, 0);
      free(bytes);
      if (jit_log) fprintf(stderr, "[jit] %d modules taken as one\n", count);
      return ok ? count : 0;
    }
  }
  const JitBatch& b = jit_batches[jit_seen];
  return jit_instantiate(b.bytes, b.len, b.index) ? 1 : 0;
}

// False: refused; the thread has the modules before jit_seen.
static NOINLINE bool jit_catch_up_slow(int n) {
  if (jit_refused) return false;
  // A new thread in a worker that ran another one before: its table has what that one instantiated.
  int has = jit_instance_seen();
  if (jit_seen < has) {
    if (jit_log) fprintf(stderr, "[jit] a thread's worker has %d modules already\n", has);
    jit_seen = has;
  }
  while (jit_seen < n) {
    int groups = AtomicAccess::load_acquire(&jit_group_count);
    const JitGroup* g = nullptr;
    for (int i = 0; i < groups && g == nullptr; i++) if (jit_groups[i].start == jit_seen) g = &jit_groups[i];
    if (g != nullptr) {
      if (!jit_instantiate_merged(g->bytes, g->len, g->end - g->start, g->top, 1)) break;
      jit_seen = g->end;
      continue;
    }
    if (n - jit_seen >= jit_group_min && jit_seen == (groups == 0 ? 0 : jit_groups[groups - 1].end)) {
      int was = AtomicAccess::cmpxchg(&jit_grouping, 0, 1);
      if (was == 0) {
        // Another thread may have made one since the count was read.
        if (AtomicAccess::load_acquire(&jit_group_count) == groups) jit_make_group(jit_seen, n);
        else AtomicAccess::release_store(&jit_grouping, 0);
        continue;
      }
      if (was == 1) {
        // Being made, in milliseconds. Not a futex wait of libc's: a thread parks for a snapshot there.
        // Bounded: should its maker not run (parked itself), one by one will do.
        for (int i = 0; i < 2000 && AtomicAccess::load_acquire(&jit_grouping) == 1; i++)
          __builtin_wasm_memory_atomic_wait32((int*) &jit_grouping, 1, 1000000);
        if (AtomicAccess::load_acquire(&jit_grouping) != 1) continue;
      }
    }
    int took = jit_take_block(n);
    if (took == 0) break;
    jit_seen += took;
  }
  if (jit_seen >= n) return true;
  jit_refused = true;
  jit_stop_compiling("the browser refused a module");
  return false;
}

static inline bool jit_catch_up() {
  int n = AtomicAccess::load_acquire(&jit_published);
  return jit_seen >= n || jit_catch_up_slow(n);
}

// Whether this thread has a compiled method's code, taking it now if it can.
static inline bool jit_has(JitEntry* e) {
  return jit_catch_up() || (e->zero.modules() != 0 && e->zero.modules() <= jit_seen);
}

// A thread of a restored snapshot, before snap.js rewinds it: its table holds what this JS instance
// instantiated (nothing, in a new process), whatever jit_seen in memory says. A thread with compiled
// frames needs them now; the others catch up when they next enter compiled code (jit_entry).
extern "C" EMSCRIPTEN_KEEPALIVE void jit_restore_thread() {
  jit_ask_machine();
  jit_seen = jit_instance_seen();
  if (jit_async.parked) jit_catch_up();
  jit_async.parked = 0;
  jit_async.how = 0;
}

// ---------------------------------------------------------------------------------------------
// Running a compiled method: its frame, its code, its result for the caller. From jit_entry (Zero's call)
// or straight from the compiled caller's helper (jit_call).

static const int* jit_sites_of(AotFrame* f) {
  JitFrame* jf = (JitFrame*) f;
  return (jit_built_frame(f) ? (JitEntry*) f->method->from_interpreted_entry() : jf->running)->sites;
}

#include "jit_frame.inline.hpp"

static int jit_entry(Method* m, intptr_t base, JavaThread* thread) { return jit_run(m, (JitEntry*) base, thread); }

// ---------------------------------------------------------------------------------------------

static int jit_state = -1;  // -1: not read yet; 0 off; 1 on
static const char* jit_only = nullptr;
static bool jit_eager = false, jit_fields = true, jit_inline = true, jit_callees_in = true, jit_names = false;
static bool jit_intrinsics = true, jit_arraycopy = true, jit_loops = true, jit_volatile = true, jit_writes = true;
static bool jit_hot_callees = true, jit_refs = true, jit_jumps = true, jit_nests = true;
static void jit_forget_unfit();
static bool jit_interfaces_in = true, jit_handles_in = true, jit_sync = true;
static int jit_threshold = 4000;  // -Djit.threshold; docs/jit.md compares 500 to 8000
static volatile int jit_compiled = 0, jit_wasm_bytes = 0;
static bool jit_counting = false;  // the interpreter's counts compile (jit_hot)
static bool jit_osr_on = true;     // -Djit.osr=false: an activation the interpreter runs stays there
volatile int jit_trigger = INT_MAX;  // the count at which a method's entry asks jit_hot (aot_zero.hpp)

#include "jit_receivers.inline.hpp"
#include "jit_direct.inline.hpp"

static void jit_settings() {
  if (jit_state >= 0) return;
  const char* on = Arguments::get_property("jit");
  jit_only = Arguments::get_property("jit.only");
  const char* log = Arguments::get_property("jit.log");
  const char* eager = Arguments::get_property("jit.eager");
  const char* threshold = Arguments::get_property("jit.threshold");
  jit_log = log != nullptr && strcmp(log, "true") == 0;
  jit_eager = eager != nullptr && strcmp(eager, "true") == 0;
  if (threshold != nullptr) jit_threshold = atoi(threshold);
  const char* fields = Arguments::get_property("jit.fields");  // -Djit.fields=false: field access through jit_op
  jit_fields = fields == nullptr || strcmp(fields, "false") != 0;
  const char* in_place = Arguments::get_property("jit.inline");  // -Djit.inline=false: resolved calls, casts, ... through jit_op
  jit_inline = in_place == nullptr || strcmp(in_place, "false") != 0;
  // An agent may redefine classes, and compiled code names methods, or has them in place, for good: such a program's
  // calls are all the VM's. (Not JvmtiExport::can_hotswap_or_post_breakpoint: that is set in every program.)
  if (jit_inline && JvmtiEnvBase::environments_might_exist()) {
    jit_inline = false;
    if (jit_log) fprintf(stderr, "[jit] an agent may redefine classes: every call is the VM's\n");
  }
  const char* callees = Arguments::get_property("jit.callees");  // -Djit.callees=false: no small callee in its caller's code
  jit_callees_in = callees == nullptr || strcmp(callees, "false") != 0;
  const char* stores = Arguments::get_property("jit.stores");  // these three: jit_alloc.inline.hpp
  jit_stores = stores == nullptr || strcmp(stores, "false") != 0;
  const char* arrays = Arguments::get_property("jit.arrays");
  jit_arrays = arrays == nullptr || strcmp(arrays, "false") != 0;
  const char* locks = Arguments::get_property("jit.locks");
  jit_locks = locks == nullptr || strcmp(locks, "false") != 0;
  const char* intrinsics = Arguments::get_property("jit.intrinsics");  // -Djit.intrinsics=false: JDK methods by their calls (jit_intrinsic)
  jit_intrinsics = intrinsics == nullptr || strcmp(intrinsics, "false") != 0;
  const char* copies = Arguments::get_property("jit.arraycopy");       // -Djit.arraycopy=false: of those, System.arraycopy
  jit_arraycopy = copies == nullptr || strcmp(copies, "false") != 0;
  const char* loops = Arguments::get_property("jit.loops");            // -Djit.loops=false: of those, the loops over arrays (jit_loop)
  jit_loops = loops == nullptr || strcmp(loops, "false") != 0;
  const char* volatiles = Arguments::get_property("jit.volatile");     // -Djit.volatile=false: volatile fields through jit_op
  jit_volatile = volatiles == nullptr || strcmp(volatiles, "false") != 0;
  const char* writes = Arguments::get_property("jit.writes");         // -Djit.writes=false: a small callee that writes is called
  jit_writes = writes == nullptr || strcmp(writes, "false") != 0;
  const char* names = Arguments::get_property("jit.names");    // -Djit.names=true: Java names in wasm profiles
  const char* direct = Arguments::get_property("jit.direct");  // -Djit.direct=false: calls between compiled methods through the VM
  jit_direct = jit_inline && (direct == nullptr || strcmp(direct, "false") != 0);
  const char* lazy = Arguments::get_property("jit.lazy");
  jit_lazy = lazy == nullptr || strcmp(lazy, "false") != 0;
  const char* receivers = Arguments::get_property("jit.receivers");  // -Djit.receivers=false: jit_receivers.inline.hpp
  bool receivers_on = jit_direct && jit_callees_in && (receivers == nullptr || strcmp(receivers, "false") != 0);
  if (receivers_on && on != nullptr && strcmp(on, "true") == 0) jit_receivers = (JitReceiver*) calloc((size_t) 1 << jit_receiver_bits, sizeof(JitReceiver));
  const char* refs = Arguments::get_property("jit.refs");  // -Djit.refs=false: references are read from the frame each time
  jit_refs = refs == nullptr || strcmp(refs, "false") != 0;
  const char* jumps = Arguments::get_property("jit.jumps");
  jit_jumps = jumps == nullptr || strcmp(jumps, "false") != 0;
  const char* nests = Arguments::get_property("jit.nests");  // -Djit.nests=false: a loop goes round through the dispatch
  jit_nests = nests == nullptr || strcmp(nests, "false") != 0;
  const char* hot = Arguments::get_property("jit.hot");  // -Djit.hot=false: only callees of up to jit_small bytes in place, hot or not
  jit_hot_callees = hot == nullptr || strcmp(hot, "false") != 0;
  const char* interfaces = Arguments::get_property("jit.interfaces");  // -Djit.interfaces=false: interface calls through jit_op
  jit_interfaces_in = jit_direct && (interfaces == nullptr || strcmp(interfaces, "false") != 0);
  if (jit_interfaces_in && on != nullptr && strcmp(on, "true") == 0) jit_make_interface_table();
  const char* handles = Arguments::get_property("jit.handles");  // -Djit.handles=false: invokedynamic and invokehandle through jit_op
  jit_handles_in = jit_direct && (handles == nullptr || strcmp(handles, "false") != 0);
  const char* sync = Arguments::get_property("jit.sync");  // -Djit.sync=false: synchronized methods are left to the interpreter
  jit_sync = jit_direct && (sync == nullptr || strcmp(sync, "false") != 0);
  jit_names = names != nullptr && strcmp(names, "true") == 0;
  const char* stats = Arguments::get_property("jit.stats");    // -Djit.stats=true: counts for jit_stats_text
  jit_stats = stats != nullptr && strcmp(stats, "true") == 0;
  const char* order = Arguments::get_property("jit.order");    // -Djit.order=false: jit_order.inline.hpp
  jit_order = order == nullptr || strcmp(order, "false") != 0;
  const char* room = Arguments::get_property("jit.code");  // -Djit.code=<MB>: the most machine code (jit_code), 0 no limit; else the browser's
  jit_code_option = room == nullptr ? -1 : atoi(room);
  jit_code.limit_kb = (jit_code_option >= 0 ? jit_code_option : jit_code_browser_limit()) << 10;
  jit_ask_machine();
  jit_state = on != nullptr && strcmp(on, "true") == 0 ? 1 : 0;
  const char* osr = Arguments::get_property("jit.osr");
  jit_osr_on = osr == nullptr || strcmp(osr, "false") != 0;
  jit_counting = jit_state == 1 && !jit_eager;
  bool every = jit_stats || Arguments::get_property("zero.profile") != nullptr;
  jit_trigger = every ? INT_MIN : jit_counting ? jit_threshold : INT_MAX;
}

static address jit_compile(Method* m, int osr_bci = 0, bool osr_only = false);

// Linking: compiled now only with -Djit.eager=true; else when hot (jit_count).
address Jit::entry_for(Method* m) {
  jit_settings();
  if (jit_state == 0 || !jit_eager) return nullptr;
  return jit_compile(m);
}

#include "jit_policy.inline.hpp"

static int jit_by_hits(const void* a, const void* b) {
  unsigned x = (*(const JitCount* const*) a)->hits, y = (*(const JitCount* const*) b)->hits;
  return x < y ? 1 : x > y ? -1 : 0;
}

// The counts since the last reset, as text (kept until the next call), and reset. Called from JavaScript on
// any thread, the page's included: plain memory only, no VM state. Interpreted methods: entries and
// back-edges, the most first ('j' compiled, called from compiled code too, 's' synchronized, 'n' native
// called from compiled code, 'l' left by the
// translator or compiled since, 'c' still counting towards the threshold).
extern "C" EMSCRIPTEN_KEEPALIVE const char* jit_stats_text(int top) {
  static const int size = 1 << 20;
  static char* text = nullptr;
  static const JitCount** sorted = nullptr;
  int slots = 1 << jit_count_bits;
  if (text == nullptr) text = (char*) malloc(size);
  if (sorted == nullptr) sorted = (const JitCount**) malloc(slots * sizeof(JitCount*));
  if (text == nullptr || sorted == nullptr) return "";
  int at = snprintf(text, size, "modules %d compiled %d groups %d wasm bytes %d\ndirect calls %u\ncallees compiled %u native %u synchronized %u other %u\n",
                    jit_published, jit_compiled, jit_group_count, jit_wasm_bytes, jit_direct_calls, jit_callees[CALLEE_COMPILED], jit_callees[CALLEE_NATIVE],
                    jit_callees[CALLEE_SYNCHRONIZED], jit_callees[CALLEE_OTHER]);
  for (int op = 0; op < 256; op++) {
    if (jit_op_counts[op] == 0) continue;
    const char* name = Bytecodes::is_defined(op) ? Bytecodes::name((Bytecodes::Code) op) : "?";
    at += snprintf(text + at, size - at, "op %s %u\n", name, jit_op_counts[op]);
  }
  int n = 0;
  for (int i = 0; jit_counts != nullptr && i < slots; i++) if (jit_counts[i].m != nullptr && jit_counts[i].hits != 0) sorted[n++] = &jit_counts[i];
  qsort(sorted, n, sizeof sorted[0], jit_by_hits);
  for (int i = 0; i < n && i < top && at < size - 2048; i++) {
    Method* m = sorted[i]->m;
    Symbol* k = m->klass_name(); Symbol* name = m->name(); Symbol* sig = m->signature();
    at += snprintf(text + at, size - at, "method %u %c %d %.*s.%.*s%.*s\n", sorted[i]->hits,
                   m->is_native() ? 'n' : ((ZeroEntry*) m->from_interpreted_entry())->entry_point() == (address) jit_entry ? 'j' : m->is_synchronized() ? 's' : *jit_counter(m) < 0 ? 'l' : 'c', m->code_size(),
                   MIN2(k->utf8_length(), 300), (const char*) k->base(), MIN2(name->utf8_length(), 200), (const char*) name->base(),
                   MIN2(sig->utf8_length(), 600), (const char*) sig->base());
  }
  memset(jit_op_counts, 0, sizeof jit_op_counts);
  memset(jit_callees, 0, sizeof jit_callees);
  jit_direct_calls = 0;
  for (int i = 0; jit_counts != nullptr && i < slots; i++) jit_counts[i].hits = 0;
  return text;
}

struct JitCtx { Method* m; };

static int jit_constant(void* ctx, int bci, char* kind, int64_t* value) {
  Method* m = ((JitCtx*) ctx)->m;
  methodHandle mh(Thread::current(), m);
  Bytecode_loadconstant ldc(mh, bci);
  BasicType t = ldc.result_type();
  if (is_reference_type(t)) { *kind = 'A'; return 1; }
  ConstantPool* cp = m->constants();
  int index = ldc.pool_index();
  constantTag tag = cp->tag_at(index);
  if (tag.is_int()) { *kind = 'I'; *value = cp->int_at(index); return 1; }
  if (tag.is_long()) { *kind = 'J'; *value = cp->long_at(index); return 1; }
  if (tag.is_float()) { jfloat v = cp->float_at(index); juint b; memcpy(&b, &v, 4); *kind = 'F'; *value = b; return 1; }
  if (tag.is_double()) { jdouble v = cp->double_at(index); memcpy(value, &v, 8); *kind = 'D'; return 1; }
  return 0;  // a dynamic constant of a primitive type
}

static int jit_member(void* ctx, int bci, char* out, int size) {
  // Not Bytecode_member_ref: it hands the constant pool the code as it is now, which may be the
  // interpreter's quickened one (fast_agetfield), and to_cp_index knows only Java's.
  Method* m = ((JitCtx*) ctx)->m;
  address bcp = m->bcp_from(bci);
  Bytecodes::Code c = m->java_code_at(bci);
  if (Bytecodes::code_at(m, bcp) == Bytecodes::_invokehandle) c = Bytecodes::_invokehandle;
  int index = c == Bytecodes::_invokedynamic ? (int) Bytes::get_native_u4(bcp + 1) : (int) Bytes::get_native_u2(bcp + 1);
  Symbol* sig = m->constants()->signature_ref_at(index, c);
  sig->as_C_string(out, size);
  return 1;
}

// An instance field the code may load or store in place: resolved for this bytecode, and not volatile.
static int jit_field_offset(void* ctx, int bci, int* offset) {
  Method* m = ((JitCtx*) ctx)->m;
  Bytecodes::Code c = m->java_code_at(bci);
  if (c != Bytecodes::_getfield && c != Bytecodes::_putfield) return 0;
  u2 index = Bytes::get_native_u2(m->bcp_from(bci) + 1);
  ResolvedFieldEntry* e = m->constants()->resolved_field_entry_at(index);
  if (!e->is_resolved(c) || e->is_volatile()) return 0;
  *offset = e->field_offset();
  return 1;
}

// A method that only returns a field, instance ('aload_0 getfield return') or static ('getstatic return'):
// 1 and its resolved entry, when the field is not volatile and is returned as the type it has.
static ResolvedFieldEntry* jit_getter(Method* c, char* t) {
  if (c->is_native() || c->is_abstract() || c->is_synchronized()) return nullptr;
  int at = c->is_static() ? 0 : 1;
  if (c->code_size() != at + 4 || c->size_of_parameters() != at) return nullptr;
  Bytecodes::Code load = c->is_static() ? Bytecodes::_getstatic : Bytecodes::_getfield;
  if (at == 1 && c->java_code_at(0) != Bytecodes::_aload_0) return nullptr;
  if (c->java_code_at(at) != load) return nullptr;
  Bytecodes::Code ret = c->java_code_at(at + 3);
  if (ret < Bytecodes::_ireturn || ret > Bytecodes::_areturn) return nullptr;
  u2 index = Bytes::get_native_u2(c->code_base() + at + 1);
  ResolvedFieldEntry* e = c->constants()->resolved_field_entry_at(index);
  if (!e->is_resolved(load) || e->is_volatile()) return nullptr;
  char field = (char) c->constants()->signature_ref_at(index, load)->char_at(0);
  Symbol* sig = c->signature();
  char result = (char) sig->char_at((int) (strchr((const char*) sig->base(), ')') - (const char*) sig->base()) + 1);
  bool refs = (field == 'L' || field == '[') && (result == 'L' || result == '[');
  if (!refs && field != result) return nullptr;
  *t = field;
  return e;
}

#include "jit_intrinsics.inline.hpp"

// What is resolved for the bytecode at bci, for the code to do in place (jit_module.h). What goes into the
// code is reachable from the method's own constant pool, so it is not unloaded before the method is.
// Next to never called, as far as the interpreter counts: not what AOT code runs, whose calls nobody counts.
static bool jit_rarely_called(Method* m) {
  if (m->is_native() || m->is_abstract()) return false;
  int n = *jit_counter(m);
  return n >= 0 && n < jit_threshold / 64 && m->from_interpreted_entry() == Interpreter::entry_for_method(methodHandle(Thread::current(), m));
}
static int jit_resolved(void* ctx, int bci, WjitInline* out) {
  Method* m = ((JitCtx*) ctx)->m;
  ConstantPool* cp = m->constants();
  address pc = m->code_base() + bci;
  Bytecodes::Code c = m->java_code_at(bci);
  memset(out, 0, sizeof *out);
  switch (c) {
    case Bytecodes::_getfield: case Bytecodes::_putfield: {  // its offset is jit_field_offset's
      u2 index = Bytes::get_native_u2(pc + 1);
      ResolvedFieldEntry* e = cp->resolved_field_entry_at(index);
      if (!e->is_resolved(c)) { out->kind = WJIT_COLD; return 1; }
      if (!e->is_volatile() || !jit_volatile) return 0;
      out->kind = WJIT_VOLATILE;
      out->b = (uint32_t) e->field_offset();
      out->t = (char) cp->signature_ref_at(index, c)->char_at(0);
      return 1;
    }
    case Bytecodes::_invokeinterface: {
      if (cp->resolved_method_entry_at(Bytes::get_native_u2(pc + 1))->is_resolved(c)) return jit_interface_site(m, pc, cp->resolved_method_entry_at(Bytes::get_native_u2(pc + 1)), out);
      out->kind = WJIT_COLD;
      return 1;
    }
    case Bytecodes::_invokedynamic: return jit_adapter_site(m, pc, c, out);
    case Bytecodes::_getstatic: case Bytecodes::_putstatic: {
      u2 index = Bytes::get_native_u2(pc + 1);
      ResolvedFieldEntry* e = cp->resolved_field_entry_at(index);
      if (!e->is_resolved(c)) { out->kind = WJIT_COLD; return 1; }
      if (e->is_volatile() && !jit_volatile) return 0;
      out->kind = e->is_volatile() ? WJIT_VOLATILE : WJIT_STATIC;
      out->a = (uint32_t) (uintptr_t) e->field_holder()->java_mirror_handle().ptr_raw();
      out->b = (uint32_t) e->field_offset();
      out->t = (char) cp->signature_ref_at(index, c)->char_at(0);
      return 1;
    }
    case Bytecodes::_ldc: case Bytecodes::_ldc_w: {
      Bytecodes::Code now = Bytecodes::code_at(m, pc);
      if (now == Bytecodes::_fast_aldc || now == Bytecodes::_fast_aldc_w) {
        int index = now == Bytecodes::_fast_aldc ? pc[1] : Bytes::get_native_u2(pc + 1);
        oop v = cp->resolved_reference_at(index);
        if (v == nullptr) { out->kind = WJIT_COLD; return 1; }
        if (v == Universe::the_null_sentinel()) return 0;
        out->kind = WJIT_ELEMENT;
        out->a = *(uint32_t*) ((address) cp->cache() + in_bytes(ConstantPoolCache::resolved_references_offset()));
        out->b = (uint32_t) (arrayOopDesc::base_offset_in_bytes(T_OBJECT) + index * heapOopSize);
        return out->a != 0;
      }
      int index = now == Bytecodes::_ldc ? pc[1] : Bytes::get_Java_u2(pc + 1);
      if (cp->tag_at(index).value() != JVM_CONSTANT_Class) { out->kind = WJIT_COLD; return 1; }
      out->kind = WJIT_MIRROR;
      out->a = (uint32_t) (uintptr_t) cp->resolved_klass_at(index)->java_mirror_handle().ptr_raw();
      return 1;
    }
    case Bytecodes::_checkcast: case Bytecodes::_instanceof: case Bytecodes::_new: {
      int index = Bytes::get_Java_u2(pc + 1);
      if (cp->tag_at(index).value() != JVM_CONSTANT_Class) { out->kind = WJIT_COLD; return 1; }
      Klass* k = cp->resolved_klass_at(index);
      out->a = (uint32_t) (uintptr_t) k;
      if (c != Bytecodes::_new) {
        out->kind = WJIT_CLASS;
        out->b = k->super_check_offset();
        out->c = k->can_be_primary_super() ? 1 : 0;
        if (out->c == 0 && jit_stores) out->m = 1;
        return 1;
      }
      InstanceKlass* ik = InstanceKlass::cast(k);
      if (!UseTLAB || !ik->is_initialized() || !ik->can_be_fastpath_allocated()) return 0;
      out->kind = WJIT_NEW;
      out->b = (uint32_t) (ik->size_helper() * HeapWordSize);
      return 1;
    }
    case Bytecodes::_newarray: case Bytecodes::_anewarray: return jit_new_array(cp, c, pc, out);
    case Bytecodes::_invokestatic: case Bytecodes::_invokespecial: case Bytecodes::_invokevirtual: {
      if (Bytecodes::code_at(m, pc) == Bytecodes::_invokehandle) return jit_adapter_site(m, pc, c, out);
      u2 index = Bytes::get_native_u2(pc + 1);
      ResolvedMethodEntry* e = cp->resolved_method_entry_at(index);
      if (!e->is_resolved(c)) { out->kind = WJIT_COLD; return 1; }
      bool met = false;  // known is what the interpreter went to
      Method* known;  // the callee, or for a virtual call its likely one: the class's own
      if (c != Bytecodes::_invokevirtual || e->is_vfinal()) {
        known = e->method();
        out->a = (uint32_t) (uintptr_t) known;
        out->fn = jit_function_of(known);
      } else {
        out->a = (uint32_t) (in_bytes(Klass::vtable_start_offset()) + e->table_index() * vtableEntry::size_in_bytes() +
                             in_bytes(vtableEntry::method_offset())) + 1;
        int holder = cp->klass_ref_index_at(index, c);
        known = nullptr;
        if (cp->tag_at(holder).value() == JVM_CONSTANT_Class) {
          Klass* k = cp->resolved_klass_at(holder);
          if (k->is_instance_klass() && !k->is_interface()) {
            known = k->method_at_vtable(e->table_index());
            Klass* usual = jit_usual_receiver(m, pc);
            if (usual != nullptr && usual->is_subtype_of(k)) { known = usual->method_at_vtable(e->table_index()); met = true; }
          }
        }
      }
      if (known != nullptr && known->is_method_handle_intrinsic() && jit_link_site(known, out)) return 1;
      out->kind = WJIT_CALL;
      if (known == nullptr || !known->method_holder()->is_linked()) return 1;
      out->rare = jit_rarely_called(known);
      // Not Object's own equals, hashCode, ... unseen: a call of those is nearly always of an override.
      if ((out->a & 1) == 0 || met || known->method_holder() != vmClasses::Object_klass()) out->m = (uint32_t) (uintptr_t) known;
      if (jit_intrinsic(known, out)) return 1;
      char t;
      ResolvedFieldEntry* field = jit_getter(known, &t);
      if (field == nullptr) return 1;
      out->t = t;
      if (known->is_static()) {
        out->kind = WJIT_STATIC;
        out->a = (uint32_t) (uintptr_t) field->field_holder()->java_mirror_handle().ptr_raw();
        out->b = (uint32_t) field->field_offset();
      } else {
        out->kind = WJIT_GETTER;
        out->b = (uint32_t) (uintptr_t) known;
        out->c = (uint32_t) field->field_offset();
      }
      return 1;
    }
    default: return 0;
  }
}

// The bytecodes as javac wrote them: the rewriter's fast forms back to their Java ones (their operands
// stay the rewriter's: the translator asks jit_constant and jit_member for what they name). nullptr: left.
static uint8_t* jit_java_code(Method* m) {
  int len = m->code_size();
  uint8_t* code = NEW_RESOURCE_ARRAY(uint8_t, len);
  memcpy(code, m->code_base(), len);
  methodHandle mh(Thread::current(), m);
  BytecodeStream bs(mh);
  Bytecodes::Code c;
  while ((c = bs.next()) >= 0) {
    // Object.<init>'s return registers finalizers, and a breakpoint is JVMTI's: the interpreter's.
    if (bs.raw_code() == Bytecodes::_return_register_finalizer || bs.raw_code() == Bytecodes::_breakpoint) return nullptr;
    code[bs.bci() + (bs.is_wide() ? 1 : 0)] = (uint8_t) c;
  }
  return code;
}

// Whether its return publishes final fields: another thread that sees the object sees them set. C1 has the same fence.
static int jit_makes_finals(Method* m) {
  if (!m->is_object_initializer()) return 0;
  for (JavaFieldStream fs(m->method_holder()); !fs.done(); fs.next())
    if (fs.access_flags().is_final() && !fs.access_flags().is_static()) return 1;
  return 0;
}

// A small method, for its code in place of a call (bytecode_jit.hpp says which end up there). It is
// reachable from the caller's constant pool, as jit_resolved's.
static const int jit_small = 48, jit_small_hot = 72;  // up to 100 or 160, the first run takes 6 to 15% more
static bool jit_is_hot(Method* m) { return jit_installed(m) != nullptr || *jit_counter(m) >= jit_threshold / 2; }
// The callees that were tried and hold something that cannot be in place, by address; one may push another out.
static Method* jit_unfit[1024];
static Method** jit_unfit_at(Method* m) { return &jit_unfit[((uint32_t) (uintptr_t) m >> 3) * 2654435761u >> 22]; }
static void jit_mark_unfit(void* ctx, uint32_t id) { Method* m = (Method*) (uintptr_t) id; *jit_unfit_at(m) = m; }
static void jit_forget_unfit() { memset(jit_unfit, 0, sizeof jit_unfit); }
static int jit_callee(void* ctx, uint32_t id, WjitMethod* out) {
  Method* m = (Method*) (uintptr_t) id;
  if (m->is_native() || m->is_abstract() || m->is_synchronized() || m->has_exception_handler()) return 0;
  if (jit_hot_callees && *jit_unfit_at(m) == m) return 0;
  bool hot = jit_hot_callees && jit_is_hot(m);
  if (m->code_size() > (hot ? jit_small_hot : jit_small) || !m->method_holder()->is_linked()) return 0;
  uint8_t* code = jit_java_code(m);
  if (code == nullptr) return 0;
  JitCtx* c = NEW_RESOURCE_OBJ(JitCtx);
  c->m = m;
  out->code = code;
  out->code_length = m->code_size();
  out->hot = hot ? 1 : 0;
  out->max_locals = m->max_locals();
  out->is_static = m->is_static() ? 1 : 0;
  out->fence_on_return = jit_makes_finals(m);
  out->descriptor = m->signature()->as_C_string();
  out->constant = jit_constant;
  out->member = jit_member;
  out->field = jit_field_offset;
  out->resolved = jit_resolved;
  out->ctx = c;
  return 1;
}

static address jit_compile(Method* m, int osr_bci, bool osr_only) {
  if (m->is_native() || m->is_abstract() || (m->is_synchronized() && !jit_sync)) return nullptr;
  bool direct = jit_direct && !osr_only;  // code for a loop the interpreter is in runs on the interpreter's frame
  ResourceMark rm;
  const char* holder = m->klass_name()->as_C_string();
  if (jit_only != nullptr && strncmp(holder, jit_only, strlen(jit_only)) != 0) return nullptr;

  int len = m->code_size();
  uint8_t* code = jit_java_code(m);
  if (code == nullptr) return nullptr;
  ExceptionTable et(m);
  int* handlers = NEW_RESOURCE_ARRAY(int, 3 * et.length() + 1);
  for (int i = 0; i < et.length(); i++) {
    handlers[3 * i] = et.start_pc(i);
    handlers[3 * i + 1] = et.end_pc(i);
    handlers[3 * i + 2] = et.handler_pc(i);
  }
  const char* sig = m->signature()->as_C_string();
  JitCtx ctx{m};
  WjitMethod w;
  memset(&w, 0, sizeof w);
  w.code = code;
  w.code_length = len;
  w.max_locals = m->max_locals();
  w.is_static = m->is_static() ? 1 : 0;
  w.fence_on_return = jit_makes_finals(m);
  w.descriptor = sig;
  char debug_name[512];
  if (jit_names) snprintf(debug_name, sizeof debug_name, "J %s.%s", holder, m->name()->as_C_string());
  w.debug_name = jit_names ? debug_name : nullptr;
  w.constant = jit_constant;
  w.member = jit_member;
  w.field = jit_fields ? jit_field_offset : nullptr;
  w.resolved = jit_inline ? jit_resolved : nullptr;
  w.callee = jit_inline && jit_fields && jit_callees_in ? jit_callee : nullptr;
  w.refused = jit_mark_unfit;
  w.ctx = &ctx;
  w.handlers = handlers;
  w.handler_count = et.length();
  w.osr_bci = osr_bci;
  w.poll_bit = (uint32_t) SafepointMechanism::poll_bit();
  w.array_length = arrayOopDesc::length_offset_in_bytes();
  w.base_b = arrayOopDesc::base_offset_in_bytes(T_BYTE);
  w.base_c = arrayOopDesc::base_offset_in_bytes(T_CHAR);
  w.base_s = arrayOopDesc::base_offset_in_bytes(T_SHORT);
  w.base_i = arrayOopDesc::base_offset_in_bytes(T_INT);
  w.base_j = arrayOopDesc::base_offset_in_bytes(T_LONG);
  w.base_f = arrayOopDesc::base_offset_in_bytes(T_FLOAT);
  w.base_d = arrayOopDesc::base_offset_in_bytes(T_DOUBLE);
  w.base_a = arrayOopDesc::base_offset_in_bytes(T_OBJECT);
  Klass* bool_array = Universe::boolArrayKlass();
  w.klass = UseCompactObjectHeaders || bool_array == nullptr ? -1 : oopDesc::klass_offset_in_bytes();
  w.bool_array_klass = (uint32_t) (uintptr_t) bool_array;
  w.resume_kind = (int) offset_of(JitFrame, resume_site);
  w.resume_bci = (int) offset_of(JitFrame, resume_exc_bci);
  w.resume_tos = (int) offset_of(JitFrame, called);
  if (jit_inline && UseSerialGC) {
    CardTable* ct = barrier_set_cast<CardTableBarrierSet>(BarrierSet::barrier_set())->card_table();
    w.card_base = (uint32_t) (uintptr_t) ct->byte_map_base();
    w.card_shift = CardTable::card_shift();
  }
  w.element_klass = in_bytes(ObjArrayKlass::element_klass_offset());
  w.secondary_cache = in_bytes(Klass::secondary_super_cache_offset());
  w.klass_flags = in_bytes(Klass::misc_flags_offset());
  w.klass_mirror = in_bytes(Klass::java_mirror_offset());
  w.callee_writes = jit_writes;
  w.keep_refs = jit_refs;
  w.direct_jumps = jit_jumps ? jit_nests ? 3 : 1 : 0;
  w.finalizer_bit = KlassFlags::_misc_has_finalizer;
  w.mark = (uint32_t) markWord::prototype().value();
  w.thread_tlab_top = UseTLAB ? in_bytes(JavaThread::tlab_top_offset()) : -1;
  w.thread_tlab_end = UseTLAB ? in_bytes(JavaThread::tlab_end_offset()) : -1;
  jit_alloc_offsets(&w);
  JitEntry* e = (JitEntry*) os::malloc(sizeof(JitEntry), mtCode);
  jit_calls_of(m, e, &w.calls, direct);
  char why[300];
  int module_len = 0, monitors = 0, site_count = 0;
  int* sites = nullptr;
  uint8_t* module = wjit_compile_module(&w, &module_len, &monitors, &sites, &site_count, why, sizeof why);
  if (module == nullptr) {
    if (jit_log) fprintf(stderr, "[jit] left %s.%s%s: %s\n", holder, m->name()->as_C_string(), sig, why);
    os::free(e);
    return nullptr;
  }

  pthread_mutex_lock(&jit_lock);
  if (jit_batches == nullptr) jit_batches = (JitBatch*) calloc(jit_max_batches, sizeof(JitBatch));
  int n = jit_published;
  if (n >= jit_max_batches) { pthread_mutex_unlock(&jit_lock); free(module); free(sites); os::free(e); return nullptr; }
  if (jit_full || !jit_catch_up()) { pthread_mutex_unlock(&jit_lock); free(module); free(sites); os::free(e); return nullptr; }
  if (jit_code.limit_kb > 0 && jit_code.used_kb >= jit_code.limit_kb) {
    pthread_mutex_unlock(&jit_lock);
    jit_stop_compiling("the limit for this browser");
    free(module); free(sites); os::free(e);
    return nullptr;
  }
  int index = jit_table_size();
  if (!jit_instantiate(module, module_len, index)) {
    pthread_mutex_unlock(&jit_lock);
    jit_stop_compiling("the browser refused a module");
    free(module);
    free(sites);
    os::free(e);
    return nullptr;
  }
  jit_batches[n] = { module, module_len, index };
  jit_seen = n + 1;
  AtomicAccess::release_store(&jit_published, n + 1);
  pthread_mutex_unlock(&jit_lock);

  e->zero.set_entry_point((address) jit_entry);
  if (direct) e->zero.set_compiled(index, n + 1);
  e->fn = (JitFn) (intptr_t) index;
  const char* r = strchr(sig, ')') + 1;
  e->ret = *r;
  e->monitors = monitors;
  e->sites = sites;
  e->max_locals = m->max_locals();
  e->params = m->size_of_parameters();
  e->method = m; e->receiver = !m->is_static(); e->sync = m->is_synchronized();
  e->extra_locals = m->max_locals() - m->size_of_parameters();
  e->verifier_stack = m->verifier_max_stack();
  e->stack_words = e->verifier_stack + Method::extra_stack_entries();
  e->all_words = e->extra_locals + jit_header_words + e->stack_words;
  e->cache = m->constants()->cache();
  e->mirror = m->method_holder()->java_mirror_handle().ptr_raw();
  e->code = m->code_base();
  e->osr_bci = osr_bci;
  e->osr_next = nullptr;
  jit_compiled++;
  jit_wasm_bytes += module_len;
  if (jit_log) {
    fprintf(stderr, "[jit] compiled %s.%s%s: %d bytes of wasm, table index %d", holder, m->name()->as_C_string(), sig, module_len, index);
    if (osr_bci > 0 || osr_only) fprintf(stderr, ", entered at %d", osr_bci);
    fprintf(stderr, "\n");
  }
  return (address) e;
}
