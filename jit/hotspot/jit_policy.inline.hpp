// Part of jit_zero.cpp (included there, once): when a method is compiled (the interpreter's counts), and moving a
// running activation to its compiled code (on-stack replacement).
//
// A method's count is a word of its own Method (jit_counter, aot_zero.hpp): its entries and back-edges while it
// is interpreted. Racy: a count lost costs nothing, and of a method compiled twice one code stays. At
// jit_threshold it is compiled, and its next calls are compiled code. The activation that reached it moves
// there at once: at the method's start, or at the start of the loop it is in (JitEntry's osr_bci). With direct
// calls the method's code builds a frame of its own, so a loop gets code apart from it, always from the list
// osr_next, and an activation at the method's start stays interpreted until its loops ask. The frame
// stays the interpreter's own. One that is still in another loop, because the method was compiled meanwhile,
// counts again from 0, and gets code of its own for that loop at the threshold (JitEntry's osr_next).
static const int jit_never = INT_MIN / 2;   // the count of a method that is left interpreted
static const int jit_max_loops = 8;         // codes a method may have, for as many loops

// -Djit.stats=true: how often each method was entered, called or went round a loop.
struct JitCount { Method* m; unsigned hits; };
static const int jit_count_bits = 16;
static JitCount* jit_counts = nullptr;
static NOINLINE void jit_hits(Method* m, int n) {
  if (jit_counts == nullptr) {
    JitCount* t = (JitCount*) calloc((size_t) 1 << jit_count_bits, sizeof(JitCount));
    if (AtomicAccess::cmpxchg(&jit_counts, (JitCount*) nullptr, t) != nullptr) free(t);
  }
  uint32_t mask = (1u << jit_count_bits) - 1;
  uint32_t h = (uint32_t) (((uintptr_t) m >> 3) * 2654435761u) & mask;
  for (uint32_t i = 0; i < 16; i++) {
    JitCount& c = jit_counts[(h + i) & mask];
    if (c.m != m) {
      if (c.m != nullptr) continue;
      c.m = m;
    }
    c.hits += n;
    return;
  }
}
static void jit_hit(Method* m) { jit_hits(m, 1); }

// The method's installed code, or null.
static inline JitEntry* jit_installed(Method* m) {
  address e = m->from_interpreted_entry();
  return ((ZeroEntry*) e)->entry_point() == (address) jit_entry ? (JitEntry*) e : nullptr;
}

// The code that may be entered at bci on the interpreter's frame, or null. Without direct calls any code may at 0:
// that is its normal entry.
static JitEntry* jit_enterable(Method* m, int bci) {
  JitEntry* e = jit_installed(m);
  if (jit_direct) { if (e != nullptr) e = AtomicAccess::load_acquire(&e->osr_next); }
  else if (bci == 0) return e;
  while (e != nullptr && e->osr_bci != bci) e = AtomicAccess::load_acquire(&e->osr_next);
  return e;
}


// The interpreter, at a method's entry (pc null) once its count is jit_trigger, or at one back-edge in
// jit_backedges to pc: true when the activation is to go on in compiled code (jit_osr).
NOINLINE bool jit_hot(Method* m, address pc) {
  int bci = pc == nullptr ? 0 : (int) (pc - m->code_base());
  if (Aot::profile_state != 0) for (int i = pc == nullptr ? 1 : jit_backedges; i > 0; i--) Aot::profile_count(m, pc != nullptr);
  if (jit_stats) jit_hits(m, pc == nullptr ? 1 : jit_backedges);
  if (!jit_counting) return false;
  int* count = jit_counter(m);
  int n = *count;
  if (jit_osr_on && pc != nullptr && jit_enterable(m, bci) != nullptr) return jit_catch_up();
  if (jit_full || n < jit_threshold || AtomicAccess::cmpxchg(count, n, jit_never) != n) return false;
  JitEntry* now = jit_installed(m);
  bool apart = now != nullptr || jit_direct;  // the loop's code is not the method's
  if (now == nullptr) {
    address* from = (address*) ((address) m + in_bytes(Method::from_interpreted_offset()));
    address before = m->from_interpreted_entry();
    now = (JitEntry*) jit_compile(m, jit_osr_on && !jit_direct ? bci : 0);
    if (now == nullptr) return false;
    // One code a method, for good: a parked frame finds its sites through the entry. Another thread may have been first.
    if (AtomicAccess::cmpxchg(from, before, (address) now) != before) { now = jit_installed(m); apart = true; }
    if (now == nullptr) return false;
  }
  if (!jit_osr_on) return false;
  if (pc != nullptr && apart) {  // this activation is still in the interpreter
    int loops = 1;
    JitEntry* last = now;
    for (JitEntry* next; (next = AtomicAccess::load_acquire(&last->osr_next)) != nullptr; last = next) loops++;
    JitEntry* e = loops < jit_max_loops ? (JitEntry*) jit_compile(m, bci, jit_direct) : nullptr;
    if (e == nullptr) return false;
    while (AtomicAccess::cmpxchg(&last->osr_next, (JitEntry*) nullptr, e) != nullptr) last = last->osr_next;
  }
  *count = 0;
  return pc != nullptr || !jit_direct;
}

// main_loop, asked by the interpreter (do_osr): the activation goes on in compiled code from its bcp. Afterwards
// the interpreter has it back: to leave the method (return_from_method: the result on the stack, or an exception
// pending; it checks and releases the monitors as at any return), or to go on where the compiled code could not
// (jit_give_back: a snapshot restored, or no free monitor slot).
void jit_osr(interpreterState istate, JavaThread* thread) {
  Method* m = istate->method();
  int bci = (int) (istate->bcp() - m->code_base());
  JitEntry* e = jit_enterable(m, bci);
  jit_catch_up();
  JitFrame jf;
  jf.bailed = JIT_OSR;
  jf.resume_site = 0;
  jf.running = e;
  jf.code = e->code;
  AotFrame& f = jf.f;
  f.thread = thread; f.stack = thread->zero_stack(); f.istate = istate; f.method = m;
  f.locals = istate->locals(); f.max_locals = e->max_locals;
  if (bci != 0) jit_async.state = 3;  // the code takes it back to 0
  jlong r = e->fn(&f, f.locals, &thread->poll_data()->_polling_word, istate->stack_base(), &jit_async.state);
  if (jf.bailed != JIT_OSR) return;
  intptr_t* base = istate->stack_base();
  istate->set_stack(base - 1);
  if (!thread->has_pending_exception() && e->ret != 'V') {
    if (e->ret == 'J' || e->ret == 'D') { memcpy(base - 2, &r, 8); istate->set_stack(base - 3); }
    else { base[-1] = (intptr_t) (jint) r; istate->set_stack(base - 2); }
  }
  istate->set_msg(BytecodeInterpreter::return_from_method);
}
