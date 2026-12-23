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
  w->locks = jit_locks ? 1 : 0;
}

// k is among the supers of the object's class o: the compiled checks (WJIT_CLASS, aastore) look there first, and
// HotSpot's C++ never writes it.
static inline void jit_found_super(Klass* o, Klass* k) {
  if (!k->can_be_primary_super()) o->set_secondary_super_cache(k);
}

// ---- The uncontended lock. Leaves: no safepoint, no exception. The slot (its object) is the caller's to set and
// clear. False: not done, the runtime has to (InterpreterRuntime::monitorenter / monitorexit).
// One atomic exchange, which orders everything around it (oopDesc::cas_set_mark has a full barrier on each side too).
static inline bool jit_swap_mark(oop o, markWord from, markWord to) {
  uintptr_t old = from.value();
  return __atomic_compare_exchange_n((uintptr_t*) cast_from_oop<address>(o), &old, to.value(), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
static inline bool jit_lock_fast(JavaThread* thread, oop o) {
  LockStack& held = thread->lock_stack();
  if (held.is_full()) return false;
  if (held.try_recursive_enter(o)) return true;
  markWord mark = o->mark();
  if (!mark.is_unlocked() || !jit_swap_mark(o, mark, mark.set_fast_locked())) return false;
  held.push(o);
  return true;
}
// An inflated monitor that is free or this thread's, as C1's and C2's runtime tries before the slow way
// (SharedRuntime::monitor_enter_helper): not when a safepoint is being reached.
static NOINLINE bool jit_lock_monitor(JavaThread* thread, oop o, BasicLock* lock) {
  return o->mark().has_monitor() && !SafepointSynchronize::is_synchronizing() && ObjectSynchronizer::quick_enter(o, lock, thread);
}
static inline bool jit_unlock_fast(JavaThread* thread, oop o) {
  LockStack& held = thread->lock_stack();
  markWord mark = o->mark();
  if (!mark.is_fast_locked() || !held.contains(o)) return false;
  if (held.try_recursive_exit(o)) return true;
  if (held.is_recursive(o)) return false;  // not the last one locked
  if (!jit_swap_mark(o, mark, mark.set_unlocked())) return false;
  held.remove(o);
  return true;
}

// The frame's slot for monitorenter, as the interpreter finds it (nullptr: none is free), and the one monitorexit
// frees (nullptr: not locked here).
struct JitSlots { BasicObjectLock *first, *limit; };  // the frame's monitors
static inline JitSlots jit_slots(AotFrame* f);  // of a frame that may not be complete
static inline JitSlots jit_slots_of(interpreterState istate) { return { (BasicObjectLock*) istate->stack_base(), istate->monitor_base() }; }
static inline BasicObjectLock* jit_free_slot(JitSlots s, oop o) {
  BasicObjectLock* entry = nullptr;
  for (BasicObjectLock* slot = s.first; slot != s.limit; slot++) {
    if (slot->obj() == nullptr) entry = slot;
    else if (slot->obj() == o) break;
  }
  return entry;
}
static inline BasicObjectLock* jit_held_slot(JitSlots s, oop o) {
  for (BasicObjectLock* slot = s.first; slot != s.limit; slot++) if (slot->obj() == o) return slot;
  return nullptr;
}

// 1 done, 0 an exception is pending, 2 no free slot in the frame (the state is unchanged).
static int jit_monitor(AotFrame& f, int bci, int op, intptr_t* top) {
  oop lockee = cast_to_oop((void*) top[1]);
  if (lockee == nullptr) { aot_throw_npe(f, bci); return 0; }
  if (op == Bytecodes::_monitorexit) return aot_monitorexit(f, bci, lockee) ? 1 : 0;
  if (jit_locks) {
    BasicObjectLock* slot = jit_free_slot(jit_slots_of(f.istate), lockee);
    if (slot != nullptr && jit_lock_monitor(f.thread, lockee, slot->lock())) { slot->set_obj(lockee); return 1; }
  }
  int r = aot_monitorenter(f, bci, lockee);
  return r == 0 ? 1 : r == 1 ? 0 : 2;
}

// ---- What the compiled code calls for the common case (jit_module.h, WJIT_LEAF_...): a leaf, and it must stay one that
// Asyncify leaves alone (nothing that reaches an indirect call or an import), or each call pays for its bookkeeping.
static inline HeapWord* jit_leaf_array(JavaThread* thread, uint32_t what, uint32_t klass, uint32_t length) {
  if (length > 0x00ffffff) return nullptr;  // negative too; C1's bound (max_array_allocation_length), so the size cannot overflow
  size_t size = align_up((size_t) (what >> 8) + ((size_t) length << ((what >> 4) & 15)), (size_t) MinObjAlignmentInBytes);
  address base = (address) thread + in_bytes(JavaThread::tlab_top_offset());
  address top = *(address*) base;
  if ((size_t) (*(address*) ((address) thread + in_bytes(JavaThread::tlab_end_offset())) - top) < size) return nullptr;
  *(address*) base = top + size;
  *(uintptr_t*) top = markWord::prototype().value();
  *(uint32_t*) (top + 4) = klass;
  jlong* at = (jlong*) (top + 8);  // the length and the elements, by 8 bytes: never none
  jlong* end = (jlong*) (top + size);
  if (size > 256) memset(at, 0, (address) end - (address) at);
  else do { *(volatile jlong*) at = 0; } while (++at != end);  // volatile: not a call of memset
  *(uint32_t*) (top + arrayOopDesc::length_offset_in_bytes()) = length;
  OrderAccess::storestore();
  return (HeapWord*) top;
}
// Klass::search_secondary_supers, and the cache the compiled code reads first.
static inline int jit_leaf_super(Klass* o, Klass* k) {
  if ((((*(uintx*) ((address) o + in_bytes(Klass::secondary_supers_bitmap_offset()))) >> k->hash_slot()) & 1) != 0) {
    Array<Klass*>* supers = o->secondary_supers();
    for (int i = 0; i < supers->length(); i++) if (supers->at(i) == k) { o->set_secondary_super_cache(k); return 1; }
  }
  return o == k ? 1 : 0;
}
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t jit_leaf(AotFrame* f, uint32_t what, uint32_t a, uint32_t b) {
  switch (what & 15) {
    case WJIT_LEAF_ARRAY: return (uint32_t) (uintptr_t) jit_leaf_array(JavaThread::current(), what, a, b);
    case WJIT_LEAF_SUPER: return jit_leaf_super((Klass*) (uintptr_t) a, (Klass*) (uintptr_t) b);
    default: break;
  }
  JavaThread* thread = JavaThread::current();
  JitSlots slots = jit_slots(f);
  switch (what & 15) {
    case WJIT_LEAF_LOCK: {
      oop o = cast_to_oop((void*) (uintptr_t) a);
      BasicObjectLock* slot = o == nullptr ? nullptr : jit_free_slot(slots, o);
      if (slot == nullptr || !jit_lock_fast(thread, o)) return 0;
      slot->set_obj(o);
      return 1;
    }
    case WJIT_LEAF_LOCK_METHOD: return jit_lock_fast(thread, (slots.limit - 1)->obj()) ? 1 : 0;
    case WJIT_LEAF_UNLOCK_METHOD: {
      BasicObjectLock* own = slots.limit - 1;
      for (BasicObjectLock* slot = slots.first; slot != own; slot++) if (slot->obj() != nullptr) return 0;
      if (own->obj() == nullptr || !jit_unlock_fast(thread, own->obj())) return 0;
      own->set_obj(nullptr);
      return 1;
    }
    default: {
      oop o = cast_to_oop((void*) (uintptr_t) a);
      BasicObjectLock* slot = o == nullptr ? nullptr : jit_held_slot(slots, o);
      if (slot == nullptr || !jit_unlock_fast(thread, o)) return 0;
      slot->set_obj(nullptr);
      return 1;
    }
  }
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
