#include "snap.h"

#include <emscripten.h>
#include <emscripten/console.h>
#include <emscripten/stack.h>
#include <emscripten/threading.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define SNAP_MAGIC 0x50414e53u  // "SNAP"
#define SNAP_BUF_SIZE (1 << 20)

EMSCRIPTEN_KEEPALIVE snap_registry snap_reg = {.magic = SNAP_MAGIC};

// The libraries loaded as separate modules (dlopen; Emscripten's struct dso, whose list is private to
// its dynlink.c): a restored page compiles them before the runtime starts (snapPrecompileDsos, snap.js),
// as a page's main thread may not compile one over 8 MB synchronously.
#define SNAP_DSOS 16
EMSCRIPTEN_KEEPALIVE void* snap_dsos[SNAP_DSOS + 1];  // [0]: count
EMSCRIPTEN_KEEPALIVE void snap_dso_note(void* dso) {
  for (uintptr_t i = 0; i < (uintptr_t)snap_dsos[0]; i++) if (snap_dsos[1 + i] == dso) return;  // every thread loads it
  if ((uintptr_t)snap_dsos[0] < SNAP_DSOS) { snap_dsos[1 + (uintptr_t)snap_dsos[0]] = dso; snap_dsos[0] = (void*)((uintptr_t)snap_dsos[0] + 1); }
}
EMSCRIPTEN_KEEPALIVE void** snap_dsos_addr(void) { return snap_dsos; }

// Frames of a call that went through JavaScript (libffi's JS ffi_call, see
// gen_ffi.py) on this thread's stack: Asyncify cannot unwind through them.
_Thread_local int snap_js_ffi_depth;

// A thread that parks only while it is idle (hwui's render thread, see its host RenderThread.cpp): what
// only that thread runs (Skia's GPU backend: -sASYNCIFY_REMOVE in its link, motu wjasm/link) is left out of Asyncify, so it
// must never park with such code on its stack. Not idle: it waits as usual, and parks at its next idle wait.
static _Thread_local int snap_only_idle, snap_idle_now;
EMSCRIPTEN_KEEPALIVE void snap_park_only_idle(void) { snap_only_idle = 1; }

// Set by the host (SNAP_DEBUG): log each thread as it comes back.
EMSCRIPTEN_KEEPALIVE int snap_debug;
EMSCRIPTEN_KEEPALIVE int* snap_debug_addr(void) { return &snap_debug; }

// JS (snap.js): starts the unwind, or ends the rewind it is part of.
extern void snap_unwind(snap_thread* e);
// JS: the unwind that follows is a breath (below), not a snapshot's.
extern void snap_breath(void);

// Point this worker's thread-locals back at the block a parked thread used.
// Setting __tls_base is not enough: code reaches some thread-locals through
// per-instance GOT globals (GOT.data.internal.<var>) holding absolute
// addresses, and a fresh worker's start-up pointed them into the new block
// _emscripten_tls_init allocated. __wasm_init_tls(p) sets __tls_base and
// re-applies those relocations, but also re-initialises the block from .tdata,
// so the block's live contents are saved around it.
extern void __wasm_init_tls(void* p);

EMSCRIPTEN_KEEPALIVE void snap_set_tls_base(void* p) {
  size_t n = __builtin_wasm_tls_size();
  unsigned char keep[n ? n : 1];
  memcpy(keep, p, n);
  __wasm_init_tls(p);
  memcpy(p, keep, n);
}

EMSCRIPTEN_KEEPALIVE snap_registry* snap_registry_addr(void) { return &snap_reg; }

EMSCRIPTEN_KEEPALIVE snap_thread* snap_entry_self(void) {
  pthread_t self = pthread_self();
  for (int i = 0; i < SNAP_MAX_THREADS; i++) {
    if (snap_reg.t[i].state != SNAP_FREE && snap_reg.t[i].thread == self) return &snap_reg.t[i];
  }
  return NULL;
}

// Called by snap.js on a new thread, before its entry point.
EMSCRIPTEN_KEEPALIVE snap_thread* snap_register(void* start, void* arg) {
  for (int i = 0; i < SNAP_MAX_THREADS; i++) {
    int expected = SNAP_FREE;
    snap_thread* e = &snap_reg.t[i];
    if (atomic_compare_exchange_strong(&e->state, &expected, SNAP_RUNNING)) {
      e->thread = pthread_self();
      e->start = start;
      e->arg = arg;
      e->taker = 0;
      e->wait_addr = NULL;
      if (!e->data) e->data = malloc(sizeof(snap_async_data) + SNAP_BUF_SIZE);
      return e;
    }
  }
  abort();  // more threads than the registry holds
}

EMSCRIPTEN_KEEPALIVE void snap_unregister(snap_thread* e) {
  if (e) atomic_store(&e->state, SNAP_FREE);
}

EMSCRIPTEN_KEEPALIVE int snap_live_count(void) {
  int n = 0;
  for (int i = 0; i < SNAP_MAX_THREADS; i++) n += snap_reg.t[i].state != SNAP_FREE;
  return n;
}

int snap_generation(void) { return snap_reg.generation; }

// Parks the calling thread for the snapshot. In the original process the
// call never returns (the thread's stack is unwound into its buffer and the
// worker goes idle); in a restored one it returns as the rewind completes.
static void park_self(snap_thread* e) {
  if (snap_js_ffi_depth) {
    emscripten_errf("snap: thread %p parks with %d JS ffi_call frame(s) on its stack", (void*)e->thread, snap_js_ffi_depth);
    abort();
  }
  e->data->cur = e->data + 1;
  e->data->end = (char*)(e->data + 1) + SNAP_BUF_SIZE;
  e->tls = __builtin_wasm_tls_base();
  e->sp = emscripten_stack_get_current();
  void* tls_before = __builtin_wasm_tls_base();
  void* slot_before = *(void**)((char*)tls_before + 4);  // Thread::_thr_current in java.wasm
  pthread_t self_before = pthread_self();
  uintptr_t sp_before = emscripten_stack_get_current();
  atomic_store(&e->state, SNAP_PARKING);
  snap_unwind(e);
  atomic_store(&e->state, SNAP_RUNNING);
  if (snap_debug) {
    void* tls_after = __builtin_wasm_tls_base();
    emscripten_errf("snap: back in %p: tls %p->%p slot4 %p->%p self %p->%p sp %lx->%lx", (void*)e->thread,
                    tls_before, tls_after, slot_before, *(void**)((char*)tls_after + 4),
                    (void*)self_before, (void*)pthread_self(), (unsigned long)sp_before, (unsigned long)emscripten_stack_get_current());
  }
}

// A thread that never returns to its worker's event loop holds what the browser gives back through it: every
// picture moved off a WebGL canvas (transferToImageBitmap) kept its GPU memory, 3 to 4 MB a frame, until
// the page was killed. So a thread that marks itself idle between tasks (hwui's render thread) returns to
// the loop now and then: it unwinds as for a snapshot, and rewinds in the loop's next task.
#define SNAP_BREATH_EVERY 8
static _Thread_local int snap_since_breath;

EMSCRIPTEN_KEEPALIVE void snap_set_idle(int idle) {
  snap_idle_now = idle;
  if (!idle || ++snap_since_breath < SNAP_BREATH_EVERY) return;
  // A snapshot asked for parks it at the wait that follows.
  if (snap_js_ffi_depth || atomic_load(&snap_reg.requested)) return;
  snap_thread* e = snap_entry_self();
  if (!e) return;
  snap_since_breath = 0;
  snap_breath();
  park_self(e);
}

int __real_emscripten_futex_wait(volatile void* addr, uint32_t val, double ms);

// A library that must do work on a thread while it waits (sowasm runs the WebGL calls other threads
// queue for the thread owning their context) defines this; each wait below goes through it, which calls
// `next` to wait. Not linked in: a null weak reference, and the waits are the real one.
int ecv_futex_wait(volatile void* addr, uint32_t val, double ms, int (*next)(volatile void*, uint32_t, double)) __attribute__((weak));
static int snap_next_wait(volatile void* addr, uint32_t val, double ms) {
  return ecv_futex_wait ? ecv_futex_wait(addr, val, ms, __real_emscripten_futex_wait) : __real_emscripten_futex_wait(addr, val, ms);
}

// Every blocking wait ends here. A snapshot request wakes it, the thread
// parks, and on restore the wait returns 0: a spurious wake-up, which every
// caller of a futex wait must already handle.
int __wrap_emscripten_futex_wait(volatile void* addr, uint32_t val, double ms) {
  snap_thread* e = snap_entry_self();
  if (!e) return snap_next_wait(addr, val, ms);
  // Inside a JS call (a call proxied to the main runtime thread, see proxyToMainThread in snap.js, or
  // libffi's JS fallback): JS frames on the stack, which Asyncify cannot unwind. Not a place to park:
  // the call completes, and the thread parks at its next wait.
  if (snap_js_ffi_depth) return snap_next_wait(addr, val, ms);
  // Busy on what Asyncify cannot unwind (see snap_park_only_idle): its next idle wait parks it.
  if (snap_only_idle && !snap_idle_now) return snap_next_wait(addr, val, ms);
  if (atomic_load(&snap_reg.requested)) {
    park_self(e);
    return 0;
  }
  // Wait in slices, so a request is seen even if its wake-up is missed.
  double left = ms;
  int r;
  e->wait_addr = addr;
  for (;;) {
    double slice = left < 50 ? left : 50;
    r = snap_next_wait(addr, val, slice);
    if (r != -ETIMEDOUT || atomic_load(&snap_reg.requested)) break;
    if (!isinf(ms) && (left -= slice) <= 0) break;
  }
  e->wait_addr = NULL;
  if (atomic_load(&snap_reg.requested)) {
    park_self(e);
    return 0;
  }
  return r;
}

// A Java thread in a loop that never waits: the JVM (jit/install-hotspot.sh) arms every thread's safepoint poll,
// and where a poll is answered it asks snap_asked and waits, for nothing: it parks there. Null without the JVM.
void jvm_snapshot_asked(void) __attribute__((weak));
int snap_asked(void) { return atomic_load(&snap_reg.requested); }

int snap_take(void) {
  snap_thread* self = snap_entry_self();
  if (!self) abort();  // only a registered pthread may take a snapshot
  int before = snap_reg.generation;
  self->taker = 1;
  atomic_store(&snap_reg.parked, 0);
  atomic_store(&snap_reg.requested, 1);
  if (jvm_snapshot_asked) {
    snap_js_ffi_depth++;  // a lock it waits for is not where the taker parks
    jvm_snapshot_asked();
    snap_js_ffi_depth--;
  }
  for (int i = 0; i < SNAP_MAX_THREADS; i++) {
    snap_thread* e = &snap_reg.t[i];
    if (e != self && e->state == SNAP_RUNNING && e->wait_addr) emscripten_futex_wake(e->wait_addr, INT_MAX);
  }
  park_self(self);  // snap.js writes the snapshot once every thread is parked
  // Restored: the host has bumped the generation and cleared the request.
  self->taker = 0;
  return snap_reg.generation != before;
}

// A snapshot asked by the host (the runtime thread), with no Java thread taking it: every registered
// thread parks at its next wait. The host polls snap_parked_count() against snap_live_count(); a thread
// that never waits keeps the snapshot from completing (its poll is armed only by snap_take, from a Java thread).
EMSCRIPTEN_KEEPALIVE void snap_request(void) {
  atomic_store(&snap_reg.parked, 0);
  atomic_store(&snap_reg.requested, 1);
  for (int i = 0; i < SNAP_MAX_THREADS; i++) {
    snap_thread* e = &snap_reg.t[i];
    if (e->state == SNAP_RUNNING && e->wait_addr) emscripten_futex_wake(e->wait_addr, INT_MAX);
  }
}

EMSCRIPTEN_KEEPALIVE int* snap_js_depth_addr(void) { return &snap_js_ffi_depth; }

EMSCRIPTEN_KEEPALIVE int snap_parked_count(void) { return atomic_load(&snap_reg.parked); }
