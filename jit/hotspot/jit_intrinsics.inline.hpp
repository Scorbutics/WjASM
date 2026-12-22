// Part of jit_zero.cpp (included there, once): JDK methods with a fixed meaning (vmIntrinsics.hpp), compiled in place.

// out is a WJIT_CALL of `known` (a virtual one: likely `known`). true: out says what to do instead.
static bool jit_intrinsic(Method* known, WjitInline* out) {
  switch (known->intrinsic_id()) {
    case vmIntrinsics::_Object_init: out->kind = WJIT_OBJECT_INIT; return true;
    case vmIntrinsics::_getClass: out->kind = WJIT_GET_CLASS; return true;
    case vmIntrinsics::_floatToRawIntBits: case vmIntrinsics::_intBitsToFloat:
    case vmIntrinsics::_doubleToRawLongBits: case vmIntrinsics::_longBitsToDouble: out->kind = WJIT_BITS; return true;
    default: return false;
  }
}
