// Changes of stack written by hand (coroutines, fibers): a function that returns on another stack than its caller's.
// stack.py finds those that may; rebias runs them in ecv_same_stack. When the body returns, State already holds the target's
// registers: what is left is to change the host's own stack, which is parked and woken (wasm: JSPI, rt/fibers.js;
// elsewhere: ucontext). The thread stays the same, so its locks, thread_local variables and WebGL context do too.
//
// A stack must keep its place in memory. Libraries that copy stacks away and back instead start one by returning a second
// time from a call made long before, in frames the host no longer has: the program stops with a message.
//
// wasm can only park a stack that began in WebAssembly.promising. Threads the guest makes do (ecv_thread_create); on
// another one, or without JSPI, a switch stops the program with a message.
#ifdef __wasm__
#include <emscripten/eventloop.h>
#include <emscripten/stack.h>
extern "C" {
int ecv_fiber_ok(void);
void ecv_fiber_start(void (*f)(void *), void *arg);
void ecv_fiber_wait(void *id);
void ecv_fiber_wake(void *id);
void ecv_fiber_drop(void *id);
void _emscripten_stack_restore(uintptr_t);
}
static thread_local bool can_park;
#else
#include <ucontext.h>
#endif

struct Context {
  uint64_t sp, pc;   // parked: what SP and the address must be for the guest to come back to it
  uint64_t top = 0;  // the SP it began with; 0: the thread's first stack
  Guard *guards = nullptr;
  uint8_t *stack = nullptr;  // the host's C stack, for what has its address taken
#ifdef __wasm__
  uintptr_t at, base, end;
#else
  ucontext_t host;
#endif
};
static const size_t CONTEXT_STACK =
#ifdef __wasm__
    256 << 10;
#else
    4 << 20;
#endif

static void drop_context(Context *c) {
#ifdef __wasm__
  ecv_fiber_drop(c);
#endif
  free(c->stack);
  delete c;
}
// The guest stacks in [from, to] are no longer used: what was parked there never goes on.
static void drop_contexts(Thread *t, uint64_t from, uint64_t to) {
  std::erase_if(t->contexts, [&](Context *c) {
    if (c == t->context || !c->top || c->top < from || c->sp > to) return false;
    return drop_context(c), true;
  });
}

__attribute__((noinline)) static void run_context(Context *c) {
  Thread *t = thread();
  t->guards = nullptr;
  dispatch(nullptr, t->st, c->pc, nullptr, true);
  die("the first function of a coroutine returned");
}
#ifdef __wasm__
static void enter_context(void *p) {  // (nothing here may need the C stack before it is set)
  emscripten_stack_set_limits((void *) ((Context *) p)->base, (void *) ((Context *) p)->end);
  _emscripten_stack_restore(((Context *) p)->at);
  run_context((Context *) p);
}
__attribute__((noinline)) static void park(Context *c) {
  ecv_fiber_wait(c);
  emscripten_stack_set_limits((void *) c->base, (void *) c->end);
  _emscripten_stack_restore(c->at);
}
#else
static void enter_context() { run_context(self->context); }
#endif

// SP was `sp` and the return address `back` when the function began.
static void change_stack(State *st, uint64_t sp, uint64_t back) {
  Thread *t = thread();
  const uint64_t to = st->gpr.sp.qword, pc = st->gpr.pc.qword;
#ifdef __wasm__
  if (!can_park)
    die("a change of stack (coroutines, fibers) %s", ecv_fiber_ok() ? "on a thread the library did not make: not supported"
                                                                    : "needs WebAssembly JSPI, which is not available here");
#endif
  if (!t->context) t->contexts.push_back(t->context = new Context);
  Context *from = t->context, *next = nullptr;
  from->sp = sp, from->pc = back, from->guards = t->guards;
  for (Context *c : t->contexts)
    if (c != from && c->sp == to && c->pc == pc) next = c;
  const bool fresh = !next;
  if (fresh) {
    // A stack not seen yet starts at a function.
    ecv_lib *l = lib_of(pc);
    bool start = l && find(l, pc - l->bias, true);
#ifdef ECV_JIT
    start = start || (l && !l->d->fun_vmas[0] && jit::starts(l).count(pc));  // a library translated as it runs
#endif
    if (pc - THUNK >= 4 * thunks.size() && !start)
      die("a change of stack to the middle of a function (%s+0x%llx), on a stack that was never left there: not supported "
          "(a library that copies its stacks?)", l ? l->d->name : "?", (unsigned long long) (l ? pc - l->base : pc));
    drop_contexts(t, to, to);
    t->contexts.push_back(next = new Context);
    next->pc = pc, next->top = to;
    if (!(next->stack = (uint8_t *) aligned_alloc(16, CONTEXT_STACK))) die("no memory for a coroutine's stack");
  }
  t->context = next;
#ifdef __wasm__
  from->at = emscripten_stack_get_current(), from->base = emscripten_stack_get_base(), from->end = emscripten_stack_get_end();
  if (fresh) {
    next->at = next->base = (uintptr_t) next->stack + CONTEXT_STACK, next->end = (uintptr_t) next->stack;
    ecv_fiber_start(enter_context, next);
  } else {
    ecv_fiber_wake(next);
  }
  park(from);
#else
  if (fresh) {
    getcontext(&next->host);
    next->host.uc_stack.ss_sp = next->stack, next->host.uc_stack.ss_size = CONTEXT_STACK, next->host.uc_link = nullptr;
    makecontext(&next->host, enter_context, 0);
  }
  swapcontext(&from->host, &next->host);
#endif
  t->guards = from->guards;
}

// A function that may return on another stack.
extern "C" void ecv_same_stack(EcvFunc body, uint8_t *arena, State *st, uint64_t pc, ecv_lib *l) {
  const uint64_t sp = st->gpr.sp.qword, back = st->gpr.x30.qword;
  body(arena, st, pc, l);
  if (st->gpr.sp.qword != sp) change_stack(st, sp, back);
}

// ---- threads whose stack can be parked ----

#ifdef __wasm__
struct Boot {
  void *(*f)(void *);
  void *arg;
};
static void boot(void *p) {
  Boot b = *(Boot *) p;
  delete (Boot *) p;
  can_park = true;
  void *r = b.f(b.arg);
  emscripten_runtime_keepalive_pop();
  pthread_exit(r);
}
static void *boot_thread(void *p) {
  if (ecv_fiber_ok()) {
    emscripten_runtime_keepalive_push();  // the thread goes on when this returns
    ecv_fiber_start(boot, p);
    return nullptr;
  }
  Boot b = *(Boot *) p;
  delete (Boot *) p;
  return b.f(b.arg);
}
extern "C" int ecv_thread_create(pthread_t *t, const pthread_attr_t *attr, void *(*f)(void *), void *arg) {
  Boot *b = new Boot{f, arg};
  int r = pthread_create(t, attr, boot_thread, b);
  if (r) delete b;
  return r;
}
#else
extern "C" int ecv_thread_create(pthread_t *t, const pthread_attr_t *attr, void *(*f)(void *), void *arg) {
  return pthread_create(t, attr, f, arg);
}
#endif
