// Part of jit_zero.cpp (included there, once): allocation and monitors, jit_op's cases.

// -Djit.stores=false: a store into another class's array, and an interface's cast, through jit_op;
// -Djit.arrays=false: new arrays; -Djit.locks=false: monitorenter and monitorexit.
static bool jit_stores = true, jit_arrays = true, jit_locks = true;

static int jit_allocate(AotFrame& f, int bci, int op, address pc, intptr_t* top) {
  switch (op) {
    case Bytecodes::_new: {
      int index = Bytes::get_Java_u2(pc + 1);
      oop o = aot_new_fast(f, index);
      if (o == nullptr && (o = aot_new_slow(f, bci, index)) == nullptr) return 0;
      aot_put_oop(top, o);
      return 1;
    }
    case Bytecodes::_newarray: {
      oop o = aot_newarray(f, bci, (BasicType) pc[1], *(jint*) &top[1]);
      if (o == nullptr) return 0;
      aot_put_oop(top + 1, o);
      return 1;
    }
    case Bytecodes::_anewarray: {
      oop o = aot_anewarray(f, bci, Bytes::get_Java_u2(pc + 1), *(jint*) &top[1]);
      if (o == nullptr) return 0;
      aot_put_oop(top + 1, o);
      return 1;
    }
    case Bytecodes::_multianewarray: {
      int dims = pc[3];
      AOT_VM(f, bci, InterpreterRuntime::multianewarray(f.thread, (jint*) &top[dims]));
      oop o = aot_vm_result(f);
      if (o == nullptr) return 0;
      aot_put_oop(top + dims, o);
      return 1;
    }
    default: return 2;
  }
}

// What jit_resolved says of a newarray or anewarray: WJIT_NEW_ARRAY, once its class exists.
static int jit_new_array(ConstantPool* cp, Bytecodes::Code c, address pc, WjitInline* out) {
  if (!jit_arrays || !UseTLAB) return 0;
  Klass* k;
  BasicType element = T_OBJECT;
  if (c == Bytecodes::_newarray) {
    element = (BasicType) pc[1];
    k = Universe::typeArrayKlass(element);
  } else {
    int index = Bytes::get_Java_u2(pc + 1);
    if (cp->tag_at(index).value() != JVM_CONSTANT_Class) return 0;
    k = cp->resolved_klass_at(index)->array_klass_or_null();
  }
  if (k == nullptr) return 0;
  out->kind = WJIT_NEW_ARRAY;
  out->a = (uint32_t) (uintptr_t) k;
  out->b = (uint32_t) arrayOopDesc::base_offset_in_bytes(element);
  out->c = (uint32_t) exact_log2(type2aelembytes(element));
  return 1;
}
static void jit_alloc_offsets(WjitMethod* w) {
  w->weak_memory = jit_order ? (uint32_t) (uintptr_t) &wjasm_weak_memory : 0;
  if (jit_stores) w->super_check_offset = in_bytes(Klass::super_check_offset_offset());
  w->secondary_supers = in_bytes(Klass::secondary_supers_offset());
  w->secondary_bitmap = in_bytes(Klass::secondary_supers_bitmap_offset());
  static_assert(sizeof(uintx) == 4 && sizeof(BasicObjectLock) == 8, "as the translator reads them");
  assert(Array<Klass*>::base_offset_in_bytes() == 4, "as the translator reads them");
  if (jit_locks) {
    w->lock_stack_top = in_bytes(JavaThread::lock_stack_top_offset());
    w->lock_stack_end = LockStack::end_offset();
  }
}

// k is among the supers of the object's class o: the compiled checks (WJIT_CLASS, aastore) look there first, and
// HotSpot's C++ never writes it.
static inline void jit_found_super(Klass* o, Klass* k) {
  if (!k->can_be_primary_super() && o != k) o->set_secondary_super_cache(k);
}

// ---- The uncontended lock, for the helpers: what the compiled code does in place (translate_alloc.inc, LOCKS), and
// an inflated monitor nobody holds. Leaves: no safepoint, no exception. The slot (its object) is the caller's to set
// and clear. False: not done, the runtime has to (InterpreterRuntime::monitorenter / monitorexit).
static NOINLINE bool jit_lock_monitor(JavaThread* thread, oop o, BasicLock* lock) {
  // As SharedRuntime::monitor_enter_helper, C1's and C2's: not when a safepoint is being reached.
  return !SafepointSynchronize::is_synchronizing() && ObjectSynchronizer::quick_enter(o, lock, thread);
}
static inline bool jit_lock_fast(JavaThread* thread, oop o, BasicLock* lock) {
  LockStack& held = thread->lock_stack();
  if (held.is_full()) return false;
  if (held.try_recursive_enter(o)) return true;
  markWord mark = o->mark();
  if (mark.is_unlocked()) {
    if (o->cas_set_mark(mark.set_fast_locked(), mark) != mark) return false;
    held.push(o);
    return true;
  }
  return mark.has_monitor() && jit_lock_monitor(thread, o, lock);
}
static inline bool jit_unlock_fast(JavaThread* thread, oop o) {
  LockStack& held = thread->lock_stack();
  markWord mark = o->mark();
  if (!mark.is_fast_locked() || !held.contains(o)) return false;
  if (held.try_recursive_exit(o)) return true;
  if (held.is_recursive(o)) return false;  // not the last one locked
  if (o->cas_set_mark(mark.set_unlocked(), mark) != mark) return false;
  held.remove(o);
  return true;
}

// 1 done, 0 an exception is pending, 2 no free slot in the frame (the state is unchanged).
static int jit_monitor(AotFrame& f, int bci, int op, intptr_t* top) {
  oop lockee = cast_to_oop((void*) top[1]);
  if (lockee == nullptr) { aot_throw_npe(f, bci); return 0; }
  if (!jit_locks) {
    if (op == Bytecodes::_monitorexit) return aot_monitorexit(f, bci, lockee) ? 1 : 0;
    int r = aot_monitorenter(f, bci, lockee);
    return r == 0 ? 1 : r == 1 ? 0 : 2;
  }
  BasicObjectLock* limit = f.istate->monitor_base();
  BasicObjectLock* slot = (BasicObjectLock*) f.istate->stack_base();
  if (op == Bytecodes::_monitorexit) {
    while (slot != limit && slot->obj() != lockee) slot++;
    if (slot == limit) return aot_monitorexit(f, bci, lockee) ? 1 : 0;  // not locked here: it throws
    if (jit_unlock_fast(f.thread, lockee)) slot->set_obj(nullptr);
    else InterpreterRuntime::monitorexit(slot);
    return 1;
  }
  BasicObjectLock* entry = nullptr;  // aot_monitorenter's
  for (; slot != limit; slot++) {
    if (slot->obj() == nullptr) entry = slot;
    else if (slot->obj() == lockee) break;
  }
  if (entry == nullptr) return 2;
  if (jit_lock_fast(f.thread, lockee, entry->lock())) { entry->set_obj(lockee); return 1; }
  entry->set_obj(lockee);
  AOT_VM(f, bci, InterpreterRuntime::monitorenter(f.thread, entry));
  return f.thread->has_pending_exception() ? 0 : 1;
}

// A method returned with monitors still held (javac never writes one): as the interpreter's return, they are
// released, and an IllegalMonitorStateException is its result, over any other exception.
static NOINLINE void jit_release_left(AotFrame& f) {
  BasicObjectLock* limit = f.istate->monitor_base();
  bool left = false;
  for (BasicObjectLock* slot = (BasicObjectLock*) f.istate->stack_base(); slot != limit; slot++) {
    if (slot->obj() == nullptr) continue;
    InterpreterRuntime::monitorexit(slot);
    left = true;
  }
  if (!left) return;
  f.thread->clear_pending_exception();
  f.thread->set_last_Java_frame();
  InterpreterRuntime::throw_illegal_monitor_state_exception(f.thread);
  f.thread->reset_last_Java_frame();
}
