// Part of jit_zero.cpp (included there, once): calls from compiled code (jit_op's invokes, jit_invoke_k), and
// the frame a compiled callee runs in (jit_run).

// The method a method handle intrinsic ends in, and its arguments' top of stack (a linkTo's MemberName
// popped): methodHandles_zero.cpp's entries without their call. nullptr: let them do it (they throw).
static inline Method* jit_handle_target(Method* m, intptr_t** tos) {
  intptr_t* top = *tos;
  vmIntrinsics::ID id = m->intrinsic_id();
  if (id == vmIntrinsics::_invokeBasic) {
    oop mh = cast_to_oop((void*) top[m->size_of_parameters()]);
    if (mh == nullptr) return nullptr;
    oop entry = java_lang_invoke_LambdaForm::vmentry(java_lang_invoke_MethodHandle::form(mh));
    return (Method*) java_lang_invoke_MemberName::vmtarget(entry);
  }
  if (id != vmIntrinsics::_linkToStatic && id != vmIntrinsics::_linkToSpecial && id != vmIntrinsics::_linkToVirtual) return nullptr;
  oop member = cast_to_oop((void*) top[1]);
  if (member == nullptr) return nullptr;
  Method* target = (Method*) java_lang_invoke_MemberName::vmtarget(member);
  top++;
  if (id == vmIntrinsics::_linkToSpecial && top[target->size_of_parameters()] == 0) return nullptr;
  if (id == vmIntrinsics::_linkToVirtual) {
    oop rcvr = cast_to_oop((void*) top[target->size_of_parameters()]);
    if (rcvr == nullptr) return nullptr;
    target = rcvr->klass()->method_at_vtable((int) java_lang_invoke_MemberName::vmindex(member));
  }
  *tos = top;
  return target;
}

static NOINLINE void jit_count_call(Method* callee, bool compiled) {
  jit_callees[compiled ? CALLEE_COMPILED : callee->is_native() ? CALLEE_NATIVE : callee->is_synchronized() ? CALLEE_SYNCHRONIZED : CALLEE_OTHER]++;
  if (compiled || callee->is_native()) jit_hit(callee);
}

// After a call: the caller's frame again, its result on top. False: an exception is pending.
static inline bool jit_called(AotFrame& f) {
  f.istate->set_stack(f.stack->sp() - 1);
  f.stack->set_sp(f.istate->stack_limit() + 1);
  return !f.thread->has_pending_exception();
}

// Any other callee: a method handle's intrinsic (its target may be compiled), the interpreter's, a native.
// Apart from jit_call, as everything uncommon on a call's way is (NOINLINE): Asyncify checks its state
// around each call in a function it instruments, whether or not that call is reached.
static NOINLINE bool jit_call_other(AotFrame& f, Method* callee, intptr_t* new_tos) {
  address entry = callee->from_interpreted_entry();
  bool compiled = false;
  if (callee->is_method_handle_intrinsic()) {
    Method* target = jit_handle_target(callee, &new_tos);
    if (target != nullptr) {
      callee = target;
      entry = callee->from_interpreted_entry();
      compiled = ((ZeroEntry*) entry)->entry_point() == (address) jit_entry;
    }
  }
  f.istate->set_stack(new_tos);
  f.stack->set_sp(new_tos + 1);
  if (jit_stats) jit_count_call(callee, compiled);
  if (compiled) jit_run(callee, (JitEntry*) entry, f.thread);
  else Interpreter::invoke_method(callee, entry, f.thread);
  return jit_called(f);
}

// aot_invoke, but a callee the JIT compiled is run from here: no way through the interpreter's
// invoke_method and an indirect call of its entry.
static inline bool jit_call(AotFrame& f, Method* callee, int bci, intptr_t* new_tos) {
  f.istate->set_bcp((jit_built_frame(&f) ? f.method->code_base() : ((JitFrame&) f).code) + bci);  // no `code` in a frame compiled code built
  address entry = callee->from_interpreted_entry();
  if (((ZeroEntry*) entry)->entry_point() != (address) jit_entry) return jit_call_other(f, callee, new_tos);
  f.istate->set_stack(new_tos);
  f.stack->set_sp(new_tos + 1);
  if (jit_stats) jit_count_call(callee, true);
  jit_run(callee, (JitEntry*) entry, f.thread);
  return jit_called(f);
}

static int jit_invoke(AotFrame& f, int bci, int op, intptr_t* top) {
  address pc = f.method->code_base() + bci;
  if (op == Bytecodes::_invokedynamic) {
    ResolvedIndyEntry* e = aot_indy_fast(f, bci);
    if (e == nullptr && (e = aot_indy_slow(f, bci)) == nullptr) return 0;
    Method* callee = e->method();
    if (e->has_appendix()) { aot_store_oop(top, aot_indy_appendix(f, bci)); top--; }
    return jit_call(f, callee, bci, top) ? 1 : 0;
  }
  if (Bytecodes::code_at(f.method, pc) == Bytecodes::_invokehandle) {
    ResolvedMethodEntry* e = aot_method_fast(f, bci, Bytecodes::_invokehandle);
    if (e == nullptr && (e = aot_method_slow(f, bci, Bytecodes::_invokehandle)) == nullptr) return 0;
    Method* callee = e->method();
    if (e->has_appendix()) { aot_store_oop(top, aot_handle_appendix(f, e)); top--; }
    return jit_call(f, callee, bci, top) ? 1 : 0;
  }
  Bytecodes::Code code = (Bytecodes::Code) op;
  ResolvedMethodEntry* e = aot_method_fast(f, bci, code);
  if (e == nullptr && (e = aot_method_slow(f, bci, code)) == nullptr) return 0;
  Method* callee;
  if (code == Bytecodes::_invokestatic) callee = e->method();
  else {
    oop rcvr = cast_to_oop((void*) top[e->number_of_parameters()]);
    if (code == Bytecodes::_invokeinterface) {
      if ((callee = aot_interface_callee(f, bci, e, rcvr)) == nullptr) return 0;
    } else {
      if (rcvr == nullptr) { aot_throw_npe(f, bci); return 0; }
      callee = code == Bytecodes::_invokevirtual ? aot_virtual_callee(e, rcvr) : e->method();
    }
  }
  return jit_call(f, callee, bci, top) ? 1 : 0;
}

// A call resolved when the caller was compiled (WjitInline's a): the Method*, or its vtable entry's offset
// in the receiver's class, plus 1. rcvr: the receiver (1 for a static method). 1 done, 0 an exception is pending.
extern "C" EMSCRIPTEN_KEEPALIVE int jit_invoke_k(AotFrame* f, int bci, uint32_t target, void* rcvr, intptr_t* top) {
  jit_ready(f);
  if (rcvr == nullptr) {
    f->istate->set_stack(top);
    aot_throw_npe(*f, bci);
    return 0;
  }
  if (jit_stats) jit_direct_calls++;
  Method* callee = (target & 1) == 0 ? (Method*) (uintptr_t) target
                                     : *(Method**) ((address) cast_to_oop(rcvr)->klass() + (target - 1));
  return jit_call(*f, callee, bci, top) ? 1 : 0;
}
