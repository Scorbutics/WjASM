// Part of jit_zero.cpp (included there, once): when a method is compiled (the interpreter's counts).

// Entries and back-edges per method, the interpreter's (aot_profile); a method that reaches the threshold
// is compiled, and its next calls are compiled code. The table is racy: a count lost costs nothing, a
// method compiled twice is guarded by its state.
struct JitCount { Method* m; int n; volatile int state; unsigned hits; };  // state: 0 counting, 1 compiling or done; hits: jit_stats
static const int jit_count_bits = 16;
static JitCount* jit_counts = nullptr;
static void jit_count_one(Method* m, bool native) {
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
    if (jit_stats) c.hits++;
    if (native || c.state != 0 || ++c.n < jit_threshold) return;
    if (AtomicAccess::cmpxchg(&c.state, 0, 1) != 0) return;
    if (m->is_native() || m->is_abstract() || (m->is_synchronized() && !jit_sync)) return;
    address e = jit_compile(m);
    if (e != nullptr) {
      address* from = (address*) ((address) m + in_bytes(Method::from_interpreted_offset()));
      AtomicAccess::release_store(from, e);
    }
    return;
  }
}

void jit_count(Method* m, bool backedge) { jit_count_one(m, false); }
static void jit_hit(Method* m) { jit_count_one(m, true); }
