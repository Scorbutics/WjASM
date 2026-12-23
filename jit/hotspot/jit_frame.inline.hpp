// Part of jit_zero.cpp (included there, once): a compiled method's frame (jit_enter), and running it (jit_run).

static const int jit_header_words = 2 + (int) (align_up(sizeof(BytecodeInterpreter), wordSize) >> LogBytesPerWord);

static NOINLINE bool jit_enter_slow(AotFrame& f, Method* m, JavaThread* thread) { return aot_enter(f, m, thread); }
static NOINLINE bool jit_add_monitors(AotFrame& f, int count) { return aot_add_monitors(f, count); }

// aot_enter_k's frame, from what the entry holds, in one pass.
static inline bool jit_enter(JitFrame& jf, Method* m, JitEntry* e, JavaThread* thread) {
  AotFrame& f = jf.f;
  jf.code = e->code;
  ZeroStack* stack = thread->zero_stack();
  if (stack->available_words() < e->all_words || stack->abi_stack_available(thread) < 0) return jit_enter_slow(f, m, thread);
  intptr_t* sp = stack->sp();
  for (int i = e->extra_locals; i > 0; i--) *--sp = 0;
  intptr_t* locals = sp + (e->max_locals - 1);
  *--sp = 0;                            // next_frame, filled in by push_zero_frame
  ZeroFrame* frame = (ZeroFrame*) sp;
  *--sp = 2;                            // ZeroFrame::INTERPRETER_FRAME
  sp -= jit_header_words - 2;
  interpreterState istate = (interpreterState) sp;
  istate->set_locals(locals);
  istate->set_method(m);
  istate->set_mirror(*e->mirror);
  istate->set_self_link(istate);
  istate->set_prev_link(nullptr);
  istate->set_thread(thread);
  istate->set_bcp(e->code);
  istate->set_constants(e->cache);
  istate->set_msg(BytecodeInterpreter::method_entry);
  istate->set_oop_temp(nullptr);
  istate->set_callee(nullptr);
  istate->set_monitor_base((BasicObjectLock*) sp);
  istate->set_stack_base(sp);
  istate->set_stack(sp - 1);
  sp -= e->stack_words;
  istate->set_stack_limit(sp - 1);
  stack->set_sp(sp);
  thread->push_zero_frame(frame);
  f.thread = thread; f.stack = stack; f.method = m; f.max_locals = e->max_locals;
  f.istate = istate;
  f.locals = locals;
  return true;
}

// The result where the arguments were (aot_return_*, the type known).
static inline void jit_push_result(ZeroStack* stack, JitEntry* e, jlong r) {
  switch (e->ret) {
    case 'V': return;
    case 'Z': stack->push((intptr_t) ((jint) r & 1)); return;
    case 'B': stack->push((intptr_t) (jbyte) r); return;
    case 'C': stack->push((intptr_t) (jchar) r); return;
    case 'S': stack->push((intptr_t) (jshort) r); return;
    case 'J': case 'D': stack->alloc(2 * wordSize); memcpy(stack->sp(), &r, 8); return;
    default: stack->push((intptr_t) (jint) r); return;  // I, F (its bits), a reference
  }
}

static inline void jit_set_top(JavaThread* thread, ZeroFrame* frame) {
  *(ZeroFrame**) ((address) thread + in_bytes(JavaThread::top_zero_frame_offset())) = frame;
}

// A compiled method's own frame is the thread's top one again, after a direct call that did not return as usual.
static inline void jit_top_again(AotFrame* f) {
  jit_set_top(f->thread, (ZeroFrame*) ((intptr_t*) f->istate + jit_header_words - 1));
  f->stack->set_sp(f->istate->stack_limit() + 1);
}

// The word past the end of the frames compiled code may build, as jit_enter's check: jit_async.limit.
static inline void jit_set_limit(JavaThread* thread) { jit_async.limit = thread->zero_stack()->sp() - thread->zero_stack()->available_words(); }

static NOINLINE int jit_run_ended(JavaThread* thread, intptr_t* locals) {  // threw, or did not start: no room for its frame
  int how = jit_async.how;
  jit_async.how = 0;  // first: an exception's constructor is Java, compiled perhaps, and must not find it
  if (how == WJIT_FULL) ZeroStack::handle_overflow(thread);
  else if (how == WJIT_NULL) {  // a method handle's target, given no receiver
    thread->zero_stack()->set_sp(locals + 1);
    bool anchor = !thread->has_last_Java_frame();
    if (anchor) thread->set_last_Java_frame();
    InterpreterRuntime::throw_NullPointerException(thread);
    if (anchor) thread->reset_last_Java_frame();
  }
  else thread->zero_stack()->set_sp(locals + 1);
  return 0;
}

typedef jlong (*JitDirectFn)(JavaThread* thread, intptr_t* locals, volatile uintptr_t* polling_word, Method* method, int* async);
// Compiled code that builds its frame (bytecode_jit.hpp, CALLS), its caller being the VM.
static inline int jit_run_direct(JitEntry* e, Method* m, JavaThread* thread) {
  ZeroStack* stack = thread->zero_stack();
  if (stack->abi_stack_available(thread) < 0) { ZeroStack::handle_overflow(thread); return 0; }
  jit_set_limit(thread);
  ZeroFrame* caller = thread->top_zero_frame();
  intptr_t* locals = stack->sp() + e->params - 1;
  jlong r = ((JitDirectFn) e->fn)(thread, locals, &thread->poll_data()->_polling_word, m, &jit_async.state);
  jit_set_top(thread, caller);
  if (jit_async.how != 0) { stack->set_sp(locals + 1 - e->params); return jit_run_ended(thread, locals); }
  stack->set_sp(locals + 1);
  jit_push_result(stack, e, r);
  return 0;
}

// Refused its code (jit_catch_up_slow): interpreted on this thread.
static NOINLINE int jit_run_interpreted(Method* m, JavaThread* thread) {
  Interpreter::invoke_method(m, Interpreter::entry_for_method(methodHandle(thread, m)), thread);
  return 0;
}

static inline int jit_run(Method* m, JitEntry* e, JavaThread* thread) {
  if (!jit_has(e)) return jit_run_interpreted(m, thread);
  if (jit_direct) return jit_run_direct(e, m, thread);
  JitFrame jf;
  jf.bailed = 0;
  jf.running = e;
  jf.resume_site = 0;
  AotFrame& f = jf.f;
  if (!jit_enter(jf, m, e, thread)) return 0;
  if (e->monitors > 0 && !jit_add_monitors(f, e->monitors)) return aot_return_exception(f);
  jlong r = e->fn(&f, f.locals, &thread->poll_data()->_polling_word, f.istate->stack_base(), &jit_async.state);
  if (jf.bailed) return 0;  // the interpreter finished the method
  if (e->monitors > 0) jit_release_left(f);
  aot_leave(f);
  if (thread->has_pending_exception()) return 0;
  jit_push_result(f.stack, e, r);
  return 0;
}
