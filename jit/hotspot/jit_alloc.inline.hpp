// Part of jit_zero.cpp (included there, once): allocation and monitors, jit_op's cases.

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

// 1 done, 0 an exception is pending, 2 no free slot in the frame (the state is unchanged).
static int jit_monitor(AotFrame& f, int bci, int op, intptr_t* top) {
  oop lockee = cast_to_oop((void*) top[1]);
  if (lockee == nullptr) { aot_throw_npe(f, bci); return 0; }
  if (op == Bytecodes::_monitorexit) return aot_monitorexit(f, bci, lockee) ? 1 : 0;
  int r = aot_monitorenter(f, bci, lockee);
  return r == 0 ? 1 : r == 1 ? 0 : 2;
}
