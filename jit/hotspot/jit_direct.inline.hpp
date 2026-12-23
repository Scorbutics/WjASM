// Part of jit_zero.cpp (included there, once): direct calls (bytecode_jit.hpp, CALLS). What compiled code calls,
// by table index, when it is not another compiled method in this thread's table. The caller's frame is the
// thread's top one, its bcp at the call.

// The result a method left where its first argument was.
static jlong jit_take_result(Method* m, intptr_t* locals) {
  switch (m->result_type()) {
    case T_VOID: return 0;
    case T_LONG: case T_DOUBLE: { jlong v; memcpy(&v, locals - 1, 8); return v; }
    default: return (jlong) (jint) locals[0];
  }
}

// Any callee: native, not compiled, a method handle's intrinsic, or compiled code this thread has not got yet.
extern "C" jlong jit_stub(JavaThread* thread, intptr_t* locals, volatile uintptr_t* polling_word, Method* m, int* async) {
  if (!m->is_static() && locals[0] == 0) { jit_async.how = WJIT_NULL; return 0; }
  address entry = m->from_interpreted_entry();
  bool compiled = ((ZeroEntry*) entry)->entry_point() == (address) jit_entry;
  if (!compiled) jit_ready(jit_frame_of(thread->top_zero_frame()));  // the caller's: the VM may look at it from here
  if (!compiled && m->is_method_handle_intrinsic()) {
    vmIntrinsics::ID id = m->intrinsic_id();
    if ((id == vmIntrinsics::_linkToSpecial || id == vmIntrinsics::_linkToVirtual || id == vmIntrinsics::_linkToInterface) && locals[0] == 0) {
      jit_async.how = WJIT_NULL;  // the first argument is the receiver; the caller throws with them all still on its stack
      return 0;
    }
    intptr_t* tos = locals - m->size_of_parameters();
    Method* target = jit_handle_target(m, &tos);
    if (target != nullptr) {
      m = target;
      entry = m->from_interpreted_entry();
      compiled = ((ZeroEntry*) entry)->entry_point() == (address) jit_entry;
    } else {  // the VM's own takes its arguments from the caller's stack, where the call has popped them
      thread->top_zero_frame()->as_interpreter_frame()->interpreter_state()->set_stack(tos);
    }
  }
  if (jit_stats) jit_count_call(m, compiled);
  if (compiled && !jit_has((JitEntry*) entry)) {
    jit_ready(jit_frame_of(thread->top_zero_frame()));
    entry = Interpreter::entry_for_method(methodHandle(thread, m));
    compiled = false;
  }
  if (compiled) {
    return ((JitDirectFn) ((JitEntry*) entry)->fn)(thread, locals, polling_word, m, async);
  }
  thread->zero_stack()->set_sp(locals + 1 - m->size_of_parameters());
  Interpreter::invoke_method(m, entry, thread);
  jit_stack_again(thread);
  if (thread->has_pending_exception()) { jit_async.how = WJIT_THREW; return 0; }
  return jit_take_result(m, locals);
}

static AotFrame jit_caller(JavaThread* thread) {
  jit_ready(jit_frame_of(thread->top_zero_frame()));
  interpreterState istate = thread->top_zero_frame()->as_interpreter_frame()->interpreter_state();
  Method* m = istate->method();
  return { thread, thread->zero_stack(), istate, m, istate->locals(), m->max_locals() };
}

extern "C" jlong jit_npe_stub(JavaThread* thread, intptr_t* locals, volatile uintptr_t* polling_word, Method* m, int* async) {
  jit_async.how = WJIT_NULL;  // the caller throws
  return 0;
}

// Interface calls: a cache all sites and threads share, of what an itable's search found. An entry is a
// pointer to a record that never changes once it is there, so threads need no lock and see no half of one.
// `call` names the interface method and the interface the site asks for (the receiver has to implement it).
// Records name classes that may be unloaded: that happens with no thread between a look-up and its call (a
// safepoint), and empties the cache.
struct JitInterfaceCall { Method* method; Klass* interface; JitInterfaceCall* next; };
struct JitImplementation { Klass* klass; JitInterfaceCall* call; Method* method; };
static const int jit_implementation_slots = 4096;
static JitImplementation jit_no_implementation = { nullptr, nullptr, nullptr };
static JitImplementation** jit_implementations = nullptr;  // made with the first site
static JitInterfaceCall* jit_interface_calls[1024];
static JitImplementation* jit_records = nullptr;  // taken in turn from blocks that are kept
static volatile int jit_records_used = 0;
static const int jit_max_records = 1 << 16;

static uint32_t jit_interface_hash(JitInterfaceCall* call) { return ((uint32_t) (uintptr_t) call >> 3) * 2654435761u >> 16; }
static JitImplementation** jit_implementation_slot(Klass* k, JitInterfaceCall* call) {
  return &jit_implementations[(((uint32_t) (uintptr_t) k >> 4) ^ jit_interface_hash(call)) & (jit_implementation_slots - 1)];
}

// Its address is in compiled code, so it is there before the first method is translated.
static void jit_make_interface_table() {
  jit_records = (JitImplementation*) malloc(jit_max_records * sizeof(JitImplementation));
  JitImplementation** t = (JitImplementation**) malloc(jit_implementation_slots * sizeof(JitImplementation*));
  if (jit_records == nullptr || t == nullptr) { free(jit_records); free(t); jit_records = nullptr; jit_interfaces_in = false; return; }
  for (int i = 0; i < jit_implementation_slots; i++) t[i] = &jit_no_implementation;
  jit_implementations = t;
}

static JitInterfaceCall* jit_interface_call(Method* m, Klass* interface) {
  pthread_mutex_lock(&jit_lock);
  JitInterfaceCall** at = &jit_interface_calls[((uint32_t) (uintptr_t) m >> 3) & 1023];
  JitInterfaceCall* c = *at;
  while (c != nullptr && (c->method != m || c->interface != interface)) c = c->next;
  if (c == nullptr && (c = (JitInterfaceCall*) malloc(sizeof(JitInterfaceCall))) != nullptr) {
    *c = { m, interface, *at };
    *at = c;
  }
  pthread_mutex_unlock(&jit_lock);
  return c;
}

void jit_classes_unloaded() {  // at a safepoint
  jit_forget_receivers();
  jit_forget_unfit();
  if (jit_implementations == nullptr) return;
  for (int i = 0; i < jit_implementation_slots; i++) jit_implementations[i] = &jit_no_implementation;
  jit_records_used = 0;
}

// An interface call the cache does not answer: looked up, which throws what the interpreter would, and kept.
extern "C" jlong jit_interface_stub(JavaThread* thread, intptr_t* locals, volatile uintptr_t* polling_word, Method* unused, int* async) {
  AotFrame f = jit_caller(thread);
  int bci = (int) (f.istate->bcp() - f.method->code_base());
  ResolvedMethodEntry* e = f.istate->constants()->resolved_method_entry_at(Bytes::get_native_u2(f.istate->bcp() + 1));
  oop rcvr = cast_to_oop((void*) locals[0]);
  Method* m = aot_interface_callee(f, bci, e, rcvr);
  if (m == nullptr) { jit_async.how = WJIT_THREW; return 0; }
  if (jit_log) { ResourceMark rm(thread); fprintf(stderr, "[jit] interface call looked up in %s\n", f.method->name()->as_C_string()); }
  JitInterfaceCall* call = jit_interface_call(e->method(), e->interface_klass());
  int n = jit_records_used < jit_max_records ? AtomicAccess::fetch_then_add(&jit_records_used, 1) : jit_max_records;
  if (call != nullptr && n < jit_max_records) {
    jit_records[n] = { rcvr->klass(), call, m };
    AtomicAccess::release_store(jit_implementation_slot(rcvr->klass(), call), &jit_records[n]);
  }
  return jit_stub(thread, locals, polling_word, m, async);
}

static int jit_interface_site(Method* m, address pc, ResolvedMethodEntry* e, WjitInline* out) {
  if (!jit_interfaces_in) return 0;
  if (e->is_forced_virtual()) {  // Object's own methods
    out->kind = WJIT_CALL;
    out->a = e->is_vfinal() ? (uint32_t) (uintptr_t) e->method()
                            : (uint32_t) (in_bytes(Klass::vtable_start_offset()) + e->table_index() * vtableEntry::size_in_bytes() +
                                          in_bytes(vtableEntry::method_offset())) + 1;
    return 1;
  }
  JitInterfaceCall* call = jit_interface_call(e->method(), e->interface_klass());
  if (call == nullptr) return 0;
  out->kind = WJIT_INTERFACE;
  out->a = (uint32_t) (uintptr_t) call;
  out->b = jit_interface_hash(call);
  Klass* k = jit_usual_receiver(m, pc);
  Method* target = k == nullptr ? nullptr : jit_implementation_of(k, e);
  if (target != nullptr) { out->m = (uint32_t) (uintptr_t) target; out->k = (uint32_t) (uintptr_t) k; }
  return 1;
}

// A method's table index if it is compiled: before the method being compiled, so every thread that runs that one
// has it.
static uint32_t jit_function_of(Method* m) {
  if (!jit_direct) return 0;
  JitEntry* e = (JitEntry*) m->from_interpreted_entry();
  return e != nullptr && e->zero.entry_point() == (address) jit_entry ? (uint32_t) (uintptr_t) e->fn : 0;
}

// The rewound call's answer (JitFrame's `called`), where the interpreter looks for it.
static void jit_put_result(JitFrame* jf, int bci, intptr_t* tos) {
  jlong r;
  memcpy(&r, &jf->resume_exc_bci, 8);
  methodHandle mh(jf->f.thread, jf->f.method);
  BasicType t = Bytecode_invoke(mh, bci).result_type();
  if (jit_two_words(t)) memcpy(tos + 1, &r, 8);
  else if (t != T_VOID) tos[1] = (intptr_t) (jint) r;
}

// invokedynamic and invokehandle, resolved: a call of the adapter the VM made for the site.
static bool jit_link_site(Method* intrinsic, WjitInline* out);
static int jit_adapter_site(Method* m, address pc, Bytecodes::Code c, WjitInline* out) {
  if (!jit_handles_in) return 0;
  ConstantPool* cp = m->constants();
  Method* adapter;
  int appendix = -1;
  if (c == Bytecodes::_invokedynamic) {
    ResolvedIndyEntry* e = cp->resolved_indy_entry_at((int) Bytes::get_native_u4(pc + 1));
    if (!e->is_resolved()) { out->kind = WJIT_COLD; return 1; }
    adapter = e->method();
    if (e->has_appendix()) appendix = e->resolved_references_index();
  } else {
    ResolvedMethodEntry* e = cp->resolved_method_entry_at(Bytes::get_native_u2(pc + 1));
    if (!e->is_resolved(Bytecodes::_invokehandle)) { out->kind = WJIT_COLD; return 1; }
    adapter = e->method();
    if (e->has_appendix()) appendix = e->resolved_references_index();
    else if (adapter->is_method_handle_intrinsic() && jit_link_site(adapter, out)) return 1;  // a LambdaForm's invokeBasic
  }
  out->kind = WJIT_ADAPTER;
  out->a = (uint32_t) (uintptr_t) adapter;
  out->fn = jit_function_of(adapter);
  if (appendix >= 0) {
    out->b = (uint32_t) (arrayOopDesc::base_offset_in_bytes(T_OBJECT) + appendix * heapOopSize);
    out->c = *(uint32_t*) ((address) cp->cache() + in_bytes(ConstantPoolCache::resolved_references_offset()));
    if (out->c == 0) return 0;
  }
  return 1;
}

static bool jit_link_site(Method* intrinsic, WjitInline* out) {
  if (!jit_handles_in) return false;
  switch (intrinsic->intrinsic_id()) {
    case vmIntrinsics::_invokeBasic: out->b = WJIT_INVOKE_BASIC; break;
    case vmIntrinsics::_linkToStatic: case vmIntrinsics::_linkToSpecial: out->b = WJIT_LINK_DIRECT; break;
    case vmIntrinsics::_linkToVirtual: out->b = WJIT_LINK_VIRTUAL; break;
    default: return false;
  }
  out->kind = WJIT_LINK;
  out->a = (uint32_t) (uintptr_t) intrinsic;
  return true;
}

// A synchronized method's own lock, the frame's first monitor (the one next to monitor_base), its object there since the
// frame was made: 1, or 0 with an exception pending (jit_leaf has tried the uncontended ones). Taken before the first bytecode; let go on the way out, with
// any that a monitorenter left locked, for which the method then throws, whatever was
// pending: the interpreter's return.
static int jit_method_lock(AotFrame& f, int bci, bool lock) {
  BasicObjectLock* own = f.istate->monitor_base() - 1;
  if (lock) {
    if (jit_locks && jit_lock_monitor(f.thread, own->obj(), own->lock())) return 1;
    AOT_VM(f, bci, InterpreterRuntime::monitorenter(f.thread, own));
    return f.thread->has_pending_exception() ? 0 : 1;
  }
  bool sync = f.method->is_synchronized(), illegal = false;
  oop pending = f.thread->pending_exception();  // no safepoint until it is back
  if (pending != nullptr) f.thread->clear_pending_exception();
  for (BasicObjectLock* m = (BasicObjectLock*) f.istate->stack_base(); m < f.istate->monitor_base(); m++) {
    if (sync && m == own) continue;
    if (m->obj() != nullptr) { InterpreterRuntime::monitorexit(m); illegal = true; }
  }
  if (sync) {
    if (own->obj() != nullptr) InterpreterRuntime::monitorexit(own);
    else illegal = true;  // the method let go of it itself
  }
  if (!illegal) {
    if (pending != nullptr) f.thread->set_pending_exception(pending, nullptr, 0);
    return 1;
  }
  AOT_VM(f, bci, InterpreterRuntime::throw_illegal_monitor_state_exception(f.thread));
  return 0;
}

// Private offsets of the VM's, which an explicit instantiation may name.
#define JIT_OFFSET(name, field) \
  struct name; template <int* address> struct name##_of { friend int jit_offset(name*) { return *address; } }; \
  int jit_offset(name*); template struct name##_of<&field>;
JIT_OFFSET(JitMemberMethod, java_lang_invoke_MemberName::_method_offset)
JIT_OFFSET(JitMemberIndex, java_lang_invoke_MemberName::_vmindex_offset)

struct JitLayout {  // a friend of BytecodeInterpreter (jit/install-hotspot.sh)
  static const int frame_at;
  static void of(WjitCalls* c) {
#define JIT_OFF(field) (int) offset_of(BytecodeInterpreter, field)
    c->i_locals = JIT_OFF(_locals); c->i_method = JIT_OFF(_method); c->i_mirror = JIT_OFF(_mirror); c->i_self = JIT_OFF(_self_link);
    c->i_bcp = JIT_OFF(_bcp); c->i_constants = JIT_OFF(_constants); c->i_oop_temp = JIT_OFF(_oop_temp);
    c->i_monitor_base = JIT_OFF(_monitor_base); c->i_stack_base = JIT_OFF(_stack_base); c->i_stack = JIT_OFF(_stack);
    c->i_stack_limit = JIT_OFF(_stack_limit);
    c->frame_at = JIT_OFF(_thread);
    static_assert(offset_of(BytecodeInterpreter, _prev_link) - offset_of(BytecodeInterpreter, _thread) == offset_of(AotFrame, stack) &&
                  offset_of(BytecodeInterpreter, _self_link) - offset_of(BytecodeInterpreter, _thread) == offset_of(AotFrame, istate) &&
                  offset_of(BytecodeInterpreter, _method) - offset_of(BytecodeInterpreter, _thread) == offset_of(AotFrame, method) &&
                  offset_of(BytecodeInterpreter, _locals) - offset_of(BytecodeInterpreter, _thread) == offset_of(AotFrame, locals) &&
                  offset_of(BytecodeInterpreter, _result) - offset_of(BytecodeInterpreter, _thread) == offset_of(AotFrame, max_locals) &&
                  offset_of(JitFrame, zero_frame) + offset_of(BytecodeInterpreter, _thread) == sizeof(BytecodeInterpreter), "JitFrame lies over it");
#undef JIT_OFF
  }
};
const int JitLayout::frame_at = offset_of(BytecodeInterpreter, _thread);

static inline bool jit_built_frame(AotFrame* f) { return jit_direct && (address) f == (address) f->istate + JitLayout::frame_at; }

// The frames compiled code has only begun (translate_calls.inc, build_frame): f, and those of its callers up to one that
// is complete. A complete frame's callers all are: whoever completes one does it for them too.
static AotFrame* jit_frame_of(ZeroFrame* zf) {
  return (AotFrame*) ((address) ((intptr_t*) zf - (jit_header_words - 1)) + JitLayout::frame_at);
}
static inline JitSlots jit_slots(AotFrame* f) {
  uintptr_t begun = *(uintptr_t*) &f->method;
  if ((begun & 1) == 0) return jit_slots_of(f->istate);
  intptr_t* istate = (intptr_t*) ((address) f - JitLayout::frame_at);
  return { (BasicObjectLock*) (istate - ((JitEntry*) (begun - 1))->monitors * frame::interpreter_frame_monitor_size()), (BasicObjectLock*) istate };
}
// What ends the frame above it that was the interpreter's, or a native's, leaves the stack's end among its caller's operands. With
// jit.lazy compiled code does not set it again after a call: whoever moves it does. The caller, the top frame now, is
// complete, or the VM's.
static void jit_stack_again(JavaThread* thread) {
  ZeroFrame* zf = thread->top_zero_frame();
  if (!jit_lazy || zf == nullptr || !zf->is_interpreter_frame()) return;
  // Not through an AotFrame: in an interpreter's frame there is none.
  thread->zero_stack()->set_sp(zf->as_interpreter_frame()->interpreter_state()->stack_limit() + 1);
}
static NOINLINE void jit_complete(AotFrame* f) {
  JavaThread* thread = JavaThread::current();
  ZeroStack* stack = thread->zero_stack();
  for (bool top = true; ; top = false) {
    JitEntry* e = (JitEntry*) (*(uintptr_t*) &f->method - 1);
    interpreterState istate = (interpreterState) ((address) f - JitLayout::frame_at);
    ZeroFrame* zf = (ZeroFrame*) ((intptr_t*) istate + jit_header_words - 1);
    intptr_t* base = (intptr_t*) istate - e->monitors * frame::interpreter_frame_monitor_size();
    f->max_locals = e->max_locals;
    istate->set_mirror(*e->mirror);
    istate->set_constants(e->cache);
    istate->set_oop_temp(nullptr);
    istate->set_monitor_base((BasicObjectLock*) istate);
    istate->set_stack_base(base);
    istate->set_stack_limit(base - e->stack_words - 1);
    f->thread = thread;
    f->stack = stack;
    f->istate = istate;
    f->method = e->method;
    f->locals = (intptr_t*) zf + e->max_locals + jit_extra_words;
    if (top) stack->set_sp(base - e->stack_words);
    zf = zf->next();
    if (zf == nullptr || !zf->is_interpreter_frame()) return;
    f = jit_frame_of(zf);
    if ((*(uintptr_t*) &f->method & 1) == 0) return;
  }
}

static void jit_calls_of(Method* m, JitEntry* e, WjitCalls* c, bool direct) {
  c->a_parked = (int) offset_of(JitAsync, parked);  // whoever makes the calls
  if (!direct) return;
  c->on = 1;
  c->method = (uint32_t) (uintptr_t) m;
  c->cache = (uint32_t) (uintptr_t) m->constants()->cache();
  c->mirror = (uint32_t) (uintptr_t) m->method_holder()->java_mirror_handle().ptr_raw();
  c->code = (uint32_t) (uintptr_t) m->code_base();
  c->entry = (uint32_t) (uintptr_t) e;
  c->param_words = m->size_of_parameters();
  c->stack_words = m->verifier_max_stack() + Method::extra_stack_entries();
  c->stats = jit_stats ? 1 : 0; c->lazy = jit_lazy ? 1 : 0;
  c->extra_size = (int) (offset_of(JitFrame, bailed) - offset_of(JitFrame, resume_exc_bci));
  c->istate_size = (int) align_up(sizeof(BytecodeInterpreter), wordSize);
  c->monitor_size = frame::interpreter_frame_monitor_size() * wordSize;
  c->o_obj = in_bytes(BasicObjectLock::obj_offset());
  c->f_stack = (int) offset_of(AotFrame, stack); c->f_max_locals = (int) offset_of(AotFrame, max_locals); c->f_fn = (int) offset_of(JitFrame, called);
  JitLayout::of(c);
  c->t_top_frame = in_bytes(JavaThread::top_zero_frame_offset());
  c->t_stack = in_bytes(JavaThread::zero_stack_offset());
  c->t_sp = c->t_stack + in_bytes(ZeroStack::sp_offset());
  c->m_entry = in_bytes(Method::from_interpreted_offset());
  c->e_fn = in_bytes(ZeroEntry::function_offset()); c->e_need = in_bytes(ZeroEntry::modules_offset());
  c->a_how = (int) offset_of(JitAsync, how);
  c->a_seen = (int) offset_of(JitAsync, seen); c->a_limit = (int) offset_of(JitAsync, limit);
  c->fn_stub = (int) (uintptr_t) &jit_stub; c->fn_npe = (int) (uintptr_t) &jit_npe_stub; c->fn_interface = (int) (uintptr_t) &jit_interface_stub;
  c->interfaces = (uint32_t) (uintptr_t) jit_implementations;
  c->interface_mask = jit_implementation_slots - 1;
  c->is_sync = m->is_synchronized() ? 1 : 0;
  c->h_form = java_lang_invoke_MethodHandle::form_offset(); c->h_vmentry = java_lang_invoke_LambdaForm::vmentry_offset();
  c->h_method = jit_offset((JitMemberMethod*) nullptr); c->h_vmindex = jit_offset((JitMemberIndex*) nullptr);
  c->h_vmtarget = java_lang_invoke_ResolvedMethodName::vmtarget_offset();
  c->k_vtable = in_bytes(Klass::vtable_start_offset()) + in_bytes(vtableEntry::method_offset()); c->vtable_entry = vtableEntry::size_in_bytes();
}
