// Part of jit_zero.cpp (included there, once): JDK methods with a fixed meaning (vmIntrinsics.hpp), compiled in
// place, and the C functions compiled code calls for some of them.

// ---------------------------------------------------------------------------------------------
// LEAVES. Compiled code calls these through the function table, by the index that a C function pointer is: the
// same in every thread and in a restored snapshot. A leaf never parks, throws or lets a GC run, so the caller
// spills nothing, and its references are raw. 0 from one that does something: it did nothing, make the real call.

typedef int (*JitLeaf)(int, int, int, int, int, int);
static inline oop jit_oop(int a) { return cast_to_oop((void*) (uintptr_t) (uint32_t) a); }

// jit_leaf.h's arrays are HotSpot's (checked again when an intrinsic is used: jit_leaf_layout).
STATIC_ASSERT(sizeof(void*) == 4);
static bool jit_leaf_layout() {
  return !UseCompactObjectHeaders && arrayOopDesc::length_offset_in_bytes() == 8 && arrayOopDesc::base_offset_in_bytes(T_BYTE) == 12 &&
         arrayOopDesc::base_offset_in_bytes(T_CHAR) == 12 && arrayOopDesc::base_offset_in_bytes(T_INT) == 12 && heapOopSize == 4;
}

static CardTable::CardValue* jit_card_base = nullptr;  // Serial's; nullptr: no reference array is copied here
static int jit_card_shift = 0;

// System.arraycopy without a check of the elements to make, in bounds.
static int jit_leaf_arraycopy(int src, int src_pos, int dst, int dst_pos, int length, int) {
  oop s = jit_oop(src), d = jit_oop(dst);
  if (s == nullptr || d == nullptr) return 0;
  Klass* sk = s->klass();
  Klass* dk = d->klass();
  int lh = sk->layout_helper();
  if (lh >= 0) return 0;  // not an array
  bool refs = Klass::layout_helper_is_objArray(lh);
  if (sk != dk) {
    if (!refs || !dk->is_objArray_klass()) return 0;
    Klass* to = ObjArrayKlass::cast(dk)->element_klass();
    if (to != vmClasses::Object_klass() && !ObjArrayKlass::cast(sk)->element_klass()->is_subtype_of(to)) return 0;
  }
  if ((src_pos | dst_pos | length) < 0) return 0;
  if ((juint) src_pos + (juint) length > (juint) ((arrayOop) s)->length() || (juint) dst_pos + (juint) length > (juint) ((arrayOop) d)->length()) return 0;
  if (length == 0) return 1;
  int shift = Klass::layout_helper_log2_element_size(lh), base = Klass::layout_helper_header_size(lh);
  uint32_t bytes = (uint32_t) length << shift;
  uint8_t* to = cast_from_oop<uint8_t*>(d) + base + ((uint32_t) dst_pos << shift);
  if (refs && jit_card_base == nullptr) return 0;
  wjit_move(to, cast_from_oop<uint8_t*>(s) + base + ((uint32_t) src_pos << shift), bytes);
  if (refs) {
    CardTable::CardValue* c = jit_card_base + ((uintptr_t) to >> jit_card_shift);
    CardTable::CardValue* end = jit_card_base + (((uintptr_t) to + bytes - 1) >> jit_card_shift);
    for (; c <= end; c++) *c = CardTable::dirty_card_val();
  }
  return 1;
}

static int jit_leaf_is_instance(int mirror, int obj, int, int, int, int) {
  if (obj == 0) return 0;
  Klass* k = java_lang_Class::as_Klass(jit_oop(mirror));
  if (k == nullptr) return 0;  // a primitive type
  Klass* ok = jit_oop(obj)->klass();
  return ok == k || ok->is_subtype_of(k);
}

static int jit_leaf_is_assignable(int mirror, int from, int, int, int, int) {
  Klass* k = java_lang_Class::as_Klass(jit_oop(mirror));
  Klass* f = java_lang_Class::as_Klass(jit_oop(from));
  if (k == nullptr || f == nullptr) return mirror == from;
  return f == k || f->is_subtype_of(k);
}

// Memory for an object of `words` in the thread's buffer, its header written; the rest is the caller's to fill,
// and jit_leaf_new's to publish.
static inline HeapWord* jit_leaf_allocate(size_t words, Klass* k) {
  if (!UseTLAB) return nullptr;
  HeapWord* p = JavaThread::current()->tlab().allocate(words);
  if (p == nullptr) return nullptr;
  oopDesc::set_mark(p, markWord::prototype());
  oopDesc::release_set_klass(p, k);
  return p;
}
static inline int jit_leaf_new(HeapWord* p) { OrderAccess::storestore(); return (int) (uintptr_t) p; }

// Unsafe.allocateInstance, of an initialized class.
static int jit_leaf_allocate_instance(int, int mirror, int, int, int, int) {
  if (mirror == 0) return 0;
  Klass* k = java_lang_Class::as_Klass(jit_oop(mirror));
  if (k == nullptr || !k->is_instance_klass()) return 0;
  InstanceKlass* ik = InstanceKlass::cast(k);
  if (!ik->is_initialized() || !ik->can_be_fastpath_allocated()) return 0;
  size_t words = ik->size_helper(), header = oopDesc::header_size();
  HeapWord* p = jit_leaf_allocate(words, ik);
  if (p == nullptr) return 0;
  Copy::fill_to_words(p + header, words - header, 0);
  return jit_leaf_new(p);
}

// Object.clone, of an array or an instance without a finalizer. The copy is young: no card to mark.
static int jit_leaf_clone(int obj, int, int, int, int, int) {
  oop o = jit_oop(obj);
  Klass* k = o->klass();
  if (k->is_instance_klass()) {
    InstanceKlass* ik = InstanceKlass::cast(k);
    if (!ik->is_cloneable() || ik->reference_type() != REF_NONE || !ik->can_be_fastpath_allocated()) return 0;
  } else if (!k->is_typeArray_klass() && !k->is_objArray_klass()) return 0;
  size_t words = o->size(), header = oopDesc::header_size();
  if (words > 4096) return 0;
  HeapWord* p = jit_leaf_allocate(words, k);
  if (p == nullptr) return 0;
  wjit_move((uint8_t*) (p + header), cast_from_oop<uint8_t*>(o) + header * HeapWordSize, (uint32_t) ((words - header) * HeapWordSize));
  return jit_leaf_new(p);
}

// ---------------------------------------------------------------------------------------------

static bool jit_as(WjitInline* out, int what, char t, uint32_t c, uint32_t d) {
  out->kind = WJIT_INTRINSIC; out->b = (uint32_t) what; out->t = t; out->c = c; out->d = d;
  return true;
}
static bool jit_as_leaf(WjitInline* out, JitLeaf f, uint32_t d) { return jit_as(out, WJIT_I_LEAF, 0, (uint32_t) (uintptr_t) f, d); }

static double jit_fma(double a, double b, double c) { return fma(a, b, c); }
static double jit_fmaf(double a, double b, double c) { return fmaf((float) a, (float) b, (float) c); }
static double jit_nanos(double) { return jdouble_cast(os::javaTimeNanos()); }
static double jit_millis(double) { return jdouble_cast(os::javaTimeMillis()); }
template <typename F> static bool jit_as_math(WjitInline* out, F* f) { return jit_as(out, WJIT_I_MATH, 0, (uint32_t) (uintptr_t) f, 0); }

// Loops over arrays, as HotSpot's stubs (jit_leaf.h). -Djit.loops=false: the Java code runs.
static bool jit_loop(Method* known, WjitInline* out) {
  if (!jit_loops || !jit_leaf_layout()) return false;
  switch (known->intrinsic_id()) {
    case vmIntrinsics::_equalsL: return jit_as_leaf(out, wjit_equals_bytes, WJIT_LEAF_VALUE | 3);
    case vmIntrinsics::_equalsB: return jit_as_leaf(out, wjit_array_equals, WJIT_LEAF_VALUE);
    case vmIntrinsics::_compareToL: return jit_as_leaf(out, wjit_compare_latin1, WJIT_LEAF_VALUE | 3);
    case vmIntrinsics::_compareToU: return jit_as_leaf(out, wjit_compare_utf16, WJIT_LEAF_VALUE | 3);
    case vmIntrinsics::_indexOfL_char: return jit_as_leaf(out, wjit_index_of_byte, WJIT_LEAF_VALUE | 1);
    case vmIntrinsics::_indexOfU_char: return jit_as_leaf(out, wjit_index_of_char, WJIT_LEAF_VALUE | 1);
    case vmIntrinsics::_indexOfIL: return jit_as_leaf(out, wjit_index_of_latin1, WJIT_LEAF_VALUE | 5);
    case vmIntrinsics::_inflateStringC: case vmIntrinsics::_inflateStringB:
      return jit_as_leaf(out, wjit_inflate, WJIT_LEAF_DONE | WJIT_LEAF_WRITES | 5);
    case vmIntrinsics::_compressStringC: case vmIntrinsics::_compressStringB:
    case vmIntrinsics::_encodeISOArray: case vmIntrinsics::_encodeByteISOArray:
      return jit_as_leaf(out, wjit_compress, WJIT_LEAF_VALUE | WJIT_LEAF_WRITES | 5);
    case vmIntrinsics::_encodeAsciiArray: return jit_as_leaf(out, wjit_encode_ascii, WJIT_LEAF_VALUE | WJIT_LEAF_WRITES | 5);
    case vmIntrinsics::_getCharsStringU: return jit_as_leaf(out, wjit_get_chars, WJIT_LEAF_DONE | WJIT_LEAF_WRITES | 9);
    case vmIntrinsics::_countPositives: return jit_as_leaf(out, wjit_count_positives, WJIT_LEAF_VALUE | 1);
    case vmIntrinsics::_vectorizedHashCode: return jit_as_leaf(out, wjit_hash_code, WJIT_LEAF_VALUE | 1);
    case vmIntrinsics::_vectorizedMismatch: return jit_as_leaf(out, wjit_mismatch, WJIT_LEAF_VALUE);
    case vmIntrinsics::_updateCRC32: return jit_as_leaf(out, wjit_crc32, WJIT_LEAF_VALUE);
    case vmIntrinsics::_updateBytesCRC32: return jit_as_leaf(out, wjit_crc32_bytes, WJIT_LEAF_VALUE | 2);
    case vmIntrinsics::_updateByteBufferCRC32: return jit_as_leaf(out, wjit_crc32_memory, WJIT_LEAF_VALUE);
    case vmIntrinsics::_updateBytesCRC32C: return jit_as_leaf(out, wjit_crc32c_bytes, WJIT_LEAF_VALUE | 2);
    case vmIntrinsics::_updateDirectByteBufferCRC32C: return jit_as_leaf(out, wjit_crc32c_memory, WJIT_LEAF_VALUE);
    default: return false;
  }
}

// out is a WJIT_CALL of `known` (a virtual one: likely `known`). true: out says what to do instead.
// HotSpot gives an intrinsic_id only to the JDK's own methods.
static bool jit_intrinsic(Method* known, WjitInline* out) {
  vmIntrinsics::ID id = known->intrinsic_id();
  switch (id) {
    case vmIntrinsics::_none: return false;
    case vmIntrinsics::_Object_init: out->kind = WJIT_OBJECT_INIT; return true;
    case vmIntrinsics::_getClass: out->kind = WJIT_GET_CLASS; return true;
    case vmIntrinsics::_floatToRawIntBits: case vmIntrinsics::_intBitsToFloat:
    case vmIntrinsics::_doubleToRawLongBits: case vmIntrinsics::_longBitsToDouble: out->kind = WJIT_BITS; return true;
    default: break;
  }
  if (!jit_intrinsics) return false;  // -Djit.intrinsics=false
  bool known_only = (out->a & 1) == 0;  // the call can be of no other method
  if (id == vmIntrinsics::_hashCode) {
    if (UseCompactObjectHeaders) return false;
    return jit_as(out, WJIT_I_HASH, 0, (uint32_t) (uintptr_t) known, markWord::hash_shift);
  }
  if (id == vmIntrinsics::_clone) {
    if (known_only || !jit_leaf_layout()) return false;
    out->m = (uint32_t) (uintptr_t) known;
    return jit_as_leaf(out, jit_leaf_clone, WJIT_LEAF_REF | WJIT_LEAF_GUARD);
  }
  if (!known_only) return false;
  STATIC_ASSERT(markWord::hash_shift + markWord::hash_bits == BitsPerWord);  // so a shift alone gives the hash
  STATIC_ASSERT(markWord::monitor_value == 2 && markWord::lock_mask_in_place == 3);
  switch (id) {
    // ---- Unsafe
#define ACCESS(Type, t) \
    case vmIntrinsics::_get##Type: return jit_as(out, WJIT_I_LOAD, t, 0, 0); \
    case vmIntrinsics::_put##Type: return jit_as(out, WJIT_I_STORE, t, 0, 0); \
    case vmIntrinsics::_get##Type##Volatile: case vmIntrinsics::_get##Type##Acquire: case vmIntrinsics::_get##Type##Opaque: \
      return jit_as(out, WJIT_I_LOAD, t, 0, 1); \
    case vmIntrinsics::_put##Type##Volatile: case vmIntrinsics::_put##Type##Release: case vmIntrinsics::_put##Type##Opaque: \
      return jit_as(out, WJIT_I_STORE, t, 0, 1);
    ACCESS(Reference, 'L') ACCESS(Boolean, 'Z') ACCESS(Byte, 'B') ACCESS(Short, 'S') ACCESS(Char, 'C')
    ACCESS(Int, 'I') ACCESS(Long, 'J') ACCESS(Float, 'F') ACCESS(Double, 'D')
#undef ACCESS
#define UNALIGNED(Type, t) \
    case vmIntrinsics::_get##Type##Unaligned: return jit_as(out, WJIT_I_LOAD, t, 0, 0); \
    case vmIntrinsics::_put##Type##Unaligned: return jit_as(out, WJIT_I_STORE, t, 0, 0);
    UNALIGNED(Short, 'S') UNALIGNED(Char, 'C') UNALIGNED(Int, 'I') UNALIGNED(Long, 'J')
#undef UNALIGNED
#define SWAP(Type, t) \
    case vmIntrinsics::_compareAndSet##Type: case vmIntrinsics::_weakCompareAndSet##Type: case vmIntrinsics::_weakCompareAndSet##Type##Plain: \
    case vmIntrinsics::_weakCompareAndSet##Type##Acquire: case vmIntrinsics::_weakCompareAndSet##Type##Release: \
      return jit_as(out, WJIT_I_CAS, t, 0, 0); \
    case vmIntrinsics::_compareAndExchange##Type: case vmIntrinsics::_compareAndExchange##Type##Acquire: \
    case vmIntrinsics::_compareAndExchange##Type##Release: return jit_as(out, WJIT_I_EXCHANGE, t, 0, 0); \
    case vmIntrinsics::_getAndSet##Type: return jit_as(out, WJIT_I_GET_SET, t, 0, 0);
    SWAP(Reference, 'L') SWAP(Int, 'I') SWAP(Long, 'J') SWAP(Byte, 'B') SWAP(Short, 'S')
#undef SWAP
    case vmIntrinsics::_getAndAddInt: return jit_as(out, WJIT_I_GET_ADD, 'I', 0, 0);
    case vmIntrinsics::_getAndAddLong: return jit_as(out, WJIT_I_GET_ADD, 'J', 0, 0);
    case vmIntrinsics::_getAndAddByte: return jit_as(out, WJIT_I_GET_ADD, 'B', 0, 0);
    case vmIntrinsics::_getAndAddShort: return jit_as(out, WJIT_I_GET_ADD, 'S', 0, 0);
    case vmIntrinsics::_loadFence: case vmIntrinsics::_storeFence: case vmIntrinsics::_storeStoreFence: case vmIntrinsics::_fullFence:
      return jit_as(out, WJIT_I_FENCE, 0, 0, 0);
    case vmIntrinsics::_allocateInstance:
      return jit_leaf_layout() && jit_as_leaf(out, jit_leaf_allocate_instance, WJIT_LEAF_REF | 1);

    // ---- objects, classes, threads
    case vmIntrinsics::_identityHashCode:
      return !UseCompactObjectHeaders && jit_as(out, WJIT_I_HASH, 0, 0, markWord::hash_shift);
    case vmIntrinsics::_isInstance: return jit_as_leaf(out, jit_leaf_is_instance, WJIT_LEAF_VALUE | 1);
    case vmIntrinsics::_isAssignableFrom: return jit_as_leaf(out, jit_leaf_is_assignable, WJIT_LEAF_VALUE | 3);
    case vmIntrinsics::_currentThread: return jit_as(out, WJIT_I_THREAD, 'L', (uint32_t) in_bytes(JavaThread::vthread_offset()), 0);
    case vmIntrinsics::_currentCarrierThread: return jit_as(out, WJIT_I_THREAD, 'L', (uint32_t) in_bytes(JavaThread::threadObj_offset()), 0);
    case vmIntrinsics::_Reference_get0:  // Serial marks at a safepoint: no barrier, as Zero's own entry for it
      return UseSerialGC && jit_as(out, WJIT_I_FIELD, 'L', (uint32_t) java_lang_ref_Reference::referent_offset(), 0);
    case vmIntrinsics::_Reference_refersTo0: case vmIntrinsics::_PhantomReference_refersTo0:
      return UseSerialGC && jit_as(out, WJIT_I_FIELD_IS, 'L', (uint32_t) java_lang_ref_Reference::referent_offset(), 0);
    case vmIntrinsics::_Preconditions_checkIndex: return jit_as(out, WJIT_I_CHECK_INDEX, 'I', 0, 0);
    case vmIntrinsics::_Preconditions_checkLongIndex: return jit_as(out, WJIT_I_CHECK_INDEX, 'J', 0, 0);
    case vmIntrinsics::_arraycopy:
      if (!jit_arraycopy || !jit_leaf_layout()) return false;
      if (jit_card_base == nullptr && UseSerialGC) {
        CardTable* ct = barrier_set_cast<CardTableBarrierSet>(BarrierSet::barrier_set())->card_table();
        jit_card_shift = CardTable::card_shift();
        jit_card_base = ct->byte_map_base();
      }
      return jit_as_leaf(out, jit_leaf_arraycopy, WJIT_LEAF_DONE | WJIT_LEAF_WRITES);

    // ---- numbers
    case vmIntrinsics::_dsqrt: case vmIntrinsics::_dsqrt_strict: return jit_as(out, WJIT_I_UNARY, 'D', 0x9f, 0);
    case vmIntrinsics::_dabs: return jit_as(out, WJIT_I_UNARY, 'D', 0x99, 0);
    case vmIntrinsics::_fabs: return jit_as(out, WJIT_I_UNARY, 'F', 0x8b, 0);
    case vmIntrinsics::_ceil: return jit_as(out, WJIT_I_UNARY, 'D', 0x9b, 0);
    case vmIntrinsics::_floor: return jit_as(out, WJIT_I_UNARY, 'D', 0x9c, 0);
    case vmIntrinsics::_rint: return jit_as(out, WJIT_I_UNARY, 'D', 0x9e, 0);
    case vmIntrinsics::_iabs: return jit_as(out, WJIT_I_ABS, 'I', 0, 0);
    case vmIntrinsics::_labs: return jit_as(out, WJIT_I_ABS, 'J', 0, 0);
    case vmIntrinsics::_min: case vmIntrinsics::_min_strict: return jit_as(out, WJIT_I_CHOOSE, 'I', 0x48, 0);
    case vmIntrinsics::_max: case vmIntrinsics::_max_strict: return jit_as(out, WJIT_I_CHOOSE, 'I', 0x4a, 0);
    case vmIntrinsics::_minL: return jit_as(out, WJIT_I_CHOOSE, 'J', 0x53, 0);
    case vmIntrinsics::_maxL: return jit_as(out, WJIT_I_CHOOSE, 'J', 0x55, 0);
    case vmIntrinsics::_minF: case vmIntrinsics::_minF_strict: return jit_as(out, WJIT_I_BINARY, 'F', 0x96, 0);
    case vmIntrinsics::_maxF: case vmIntrinsics::_maxF_strict: return jit_as(out, WJIT_I_BINARY, 'F', 0x97, 0);
    case vmIntrinsics::_minD: case vmIntrinsics::_minD_strict: return jit_as(out, WJIT_I_BINARY, 'D', 0xa4, 0);
    case vmIntrinsics::_maxD: case vmIntrinsics::_maxD_strict: return jit_as(out, WJIT_I_BINARY, 'D', 0xa5, 0);
    case vmIntrinsics::_numberOfLeadingZeros_i: return jit_as(out, WJIT_I_UNARY, 'I', 0x67, 0);
    case vmIntrinsics::_numberOfTrailingZeros_i: return jit_as(out, WJIT_I_UNARY, 'I', 0x68, 0);
    case vmIntrinsics::_bitCount_i: return jit_as(out, WJIT_I_UNARY, 'I', 0x69, 0);
    case vmIntrinsics::_numberOfLeadingZeros_l: return jit_as(out, WJIT_I_UNARY, 'J', 0x79, 1);
    case vmIntrinsics::_numberOfTrailingZeros_l: return jit_as(out, WJIT_I_UNARY, 'J', 0x7a, 1);
    case vmIntrinsics::_bitCount_l: return jit_as(out, WJIT_I_UNARY, 'J', 0x7b, 1);
    case vmIntrinsics::_reverseBytes_i: return jit_as(out, WJIT_I_SWAP, 'I', 0, 0);
    case vmIntrinsics::_reverseBytes_l: return jit_as(out, WJIT_I_SWAP, 'J', 0, 0);
    case vmIntrinsics::_reverseBytes_c: return jit_as(out, WJIT_I_SWAP, 'C', 0, 0);
    case vmIntrinsics::_reverseBytes_s: return jit_as(out, WJIT_I_SWAP, 'S', 0, 0);
    // C1's calls of SharedRuntime: the same fdlibm, in C, as the Java code runs (StrictMath's FdLibm), and so the
    // same bits (JitProbeIntrinsics compares them). sinh, tanh, cbrt are not there.
    case vmIntrinsics::_dsin: return jit_as_math(out, SharedRuntime::dsin);
    case vmIntrinsics::_dcos: return jit_as_math(out, SharedRuntime::dcos);
    case vmIntrinsics::_dtan: return jit_as_math(out, SharedRuntime::dtan);
    case vmIntrinsics::_dlog: return jit_as_math(out, SharedRuntime::dlog);
    case vmIntrinsics::_dlog10: return jit_as_math(out, SharedRuntime::dlog10);
    case vmIntrinsics::_dexp: return jit_as_math(out, SharedRuntime::dexp);
    case vmIntrinsics::_dpow: return jit_as_math(out, SharedRuntime::dpow);
    case vmIntrinsics::_fmaD: return jit_as_math(out, jit_fma);
    case vmIntrinsics::_fmaF: return jit_as_math(out, jit_fmaf);
    case vmIntrinsics::_nanoTime: return jit_as_math(out, jit_nanos);
    case vmIntrinsics::_currentTimeMillis: return jit_as_math(out, jit_millis);
    case vmIntrinsics::_scopedValueCache: return jit_as(out, WJIT_I_THREAD, 'L', (uint32_t) in_bytes(JavaThread::scopedValueCache_offset()), 0);
    case vmIntrinsics::_getCharStringU: return jit_as(out, WJIT_I_CHAR, 'C', 0, 0);
    case vmIntrinsics::_putCharStringU: return jit_as(out, WJIT_I_PUT_CHAR, 'C', 0, 0);
    default: return jit_loop(known, out);
  }
}
