// Coroutines written in assembly. Part of cxxtest.cpp's report: every line is the same in wasm as
// on arm64. The switch saves what the calling convention says a function keeps, and returns on the other stack.
#include <pthread.h>
#include <setjmp.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

extern "C" void co_switch(void **save, void *const *load);
__asm__(
    ".text\n.globl co_switch\n.type co_switch, %function\n.p2align 2\nco_switch:\n"
    "  sub sp, sp, #0xb0\n"
    "  stp d8, d9, [sp]\n  stp d10, d11, [sp, #0x10]\n  stp d12, d13, [sp, #0x20]\n  stp d14, d15, [sp, #0x30]\n"
    "  stp x19, x20, [sp, #0x40]\n  stp x21, x22, [sp, #0x50]\n  stp x23, x24, [sp, #0x60]\n  stp x25, x26, [sp, #0x70]\n"
    "  stp x27, x28, [sp, #0x80]\n  stp x29, x30, [sp, #0x90]\n  str x30, [sp, #0xa0]\n"
    "  mov x2, sp\n  str x2, [x0]\n  ldr x3, [x1]\n  mov sp, x3\n"
    "  ldp d8, d9, [sp]\n  ldp d10, d11, [sp, #0x10]\n  ldp d12, d13, [sp, #0x20]\n  ldp d14, d15, [sp, #0x30]\n"
    "  ldp x19, x20, [sp, #0x40]\n  ldp x21, x22, [sp, #0x50]\n  ldp x23, x24, [sp, #0x60]\n  ldp x25, x26, [sp, #0x70]\n"
    "  ldp x27, x28, [sp, #0x80]\n  ldp x29, x30, [sp, #0x90]\n  ldr x4, [sp, #0xa0]\n"
    "  add sp, sp, #0xb0\n  ret x4\n.size co_switch, .-co_switch\n");

// The other common kind: the stack to go to comes in a register. Returns the stack left.
extern "C" void *co_jump(void *to);
__asm__(
    ".text\n.globl co_jump\n.type co_jump, %function\n.p2align 2\nco_jump:\n"
    "  sub sp, sp, #0x70\n"
    "  stp x19, x20, [sp]\n  stp x21, x22, [sp, #0x10]\n  stp x23, x24, [sp, #0x20]\n  stp x25, x26, [sp, #0x30]\n"
    "  stp x27, x28, [sp, #0x40]\n  stp x29, x30, [sp, #0x50]\n  str x30, [sp, #0x60]\n"
    "  mov x4, sp\n  mov sp, x0\n"
    "  ldp x19, x20, [sp]\n  ldp x21, x22, [sp, #0x10]\n  ldp x23, x24, [sp, #0x20]\n  ldp x25, x26, [sp, #0x30]\n"
    "  ldp x27, x28, [sp, #0x40]\n  ldp x29, x30, [sp, #0x50]\n  ldr x5, [sp, #0x60]\n"
    "  add sp, sp, #0x70\n  mov x0, x4\n  ret x5\n.size co_jump, .-co_jump\n");
// A helper that moves SP and returns to its caller, on the same stack: compilers make such ones, shared by functions.
extern "C" long co_lower(long bytes);
__asm__(
    ".text\n.globl co_lowered\n.type co_lowered, %function\n.p2align 2\nco_lowered:\n"
    "  sub x9, x9, x0\n  mov sp, x9\n  ret\n.size co_lowered, .-co_lowered\n"
    ".globl co_lower\n.type co_lower, %function\n.p2align 2\nco_lower:\n"
    "  stp x29, x30, [sp, #-16]!\n  mov x29, sp\n  mov x9, sp\n  bl co_lowered\n"
    "  mov x1, sp\n  str x0, [x1]\n  ldr x2, [sp]\n  sub x0, x29, x1\n  add x0, x0, x2\n"
    "  mov sp, x29\n  ldp x29, x30, [sp], #16\n  ret\n.size co_lower, .-co_lower\n");

// Stacks that are copied, not changed: co_shift's first return (1) goes on as a new coroutine where it is; the second (0)
// is the old one's, its frame put back. Right on arm64, refused by the runtime.
extern "C" int co_shift(void) __attribute__((returns_twice));
__asm__(
    ".text\n.globl co_shift\n.type co_shift, %function\n.p2align 2\nco_shift:\n"
    "  stp x29, x30, [sp, #-32]!\n  mov x29, sp\n  mov x0, sp\n  bl co_shift_out\n  cbz x0, 1f\n"
    "  add sp, sp, x0\n  add x29, x29, x0\n  bl co_shift_in\n  mov x0, #0\n  ldp x29, x30, [sp], #32\n  ret\n"
    "1: mov x0, #1\n  ldp x29, x30, [sp], #32\n  ret\n.size co_shift, .-co_shift\n");
static char *shift_old, shift_frame[32];
extern "C" long co_shift_out(char *sp) {
  if (shift_old) return shift_old - sp;
  shift_old = sp;
  memcpy(shift_frame, sp, sizeof shift_frame);
  return 0;
}
extern "C" void co_shift_in(void) { memcpy(shift_old, shift_frame, sizeof shift_frame); }
__attribute__((noinline)) static void shift_back(volatile int *steps) {
  volatile char deeper[300];
  deeper[0] = 1;
  *steps = *steps + deeper[0];
  co_shift();
}
extern "C" uint64_t co_copied(void) {  // 11: both returns, and the step between them
  static volatile int steps;
  std::thread([] {
    if (co_shift()) shift_back(&steps);
    else steps = steps + 10;
  }).join();
  return (uint64_t) steps;
}

// An array of variable size sets SP from a register too, and is no change of stack.
__attribute__((noinline)) static int array_of(int n) {
  volatile char a[n];
  for (int i = 0; i < n; i++) a[i] = (char) i;
  return a[n - 1] + a[n / 2];
}

namespace {
int jump_value;
void jumped(void *back) {
  for (int i = 1;; i++) jump_value = i * array_of(10 * i), back = co_jump(back);
}

struct Co {
  void *sp = nullptr, *caller = nullptr;
  void (*f)(Co &) = nullptr;
  int64_t value = 0;
  bool done = false;
  std::vector<uint64_t> own;
  uint64_t *stack;
  size_t words;

  explicit Co(void (*fn)(Co &), size_t size = 64 << 10) : f(fn), own(size / 8 + 2), words(size / 8) {
    stack = (uint64_t *) (((uintptr_t) own.data() + 15) & ~(uintptr_t) 15);
    begin(fn);
  }
  void begin(void (*fn)(Co &)) {  // again, on the same stack: what ran there is forgotten
    f = fn, done = false;
    uint64_t *p = stack + (words & ~(size_t) 1) - 22;
    memset(p, 0, 22 * 8);
    p[0xa0 / 8] = (uint64_t) (uintptr_t) &start;
    sp = p;
  }
  static thread_local Co *now;
  static void start() {
    Co &c = *now;
    c.f(c);
    c.done = true;
    c.yield(-1);
  }
  int64_t resume() {
    Co *before = now;
    now = this;
    co_switch(&caller, &sp);
    now = before;
    return value;
  }
  void yield(int64_t v) {
    value = v;
    co_switch(&sp, &caller);
  }
};
thread_local Co *Co::now;
thread_local int mine;

int64_t deep(Co &c, int n, double x) {  // a switch n frames down, with live registers on both sides
  if (!n) return c.yield((int64_t) x), (int64_t) (x * 4);
  int64_t r = deep(c, n - 1, x + 0.25);
  return r + n;
}
void generator(Co &c) {
  for (int i = 0; i < 4; i++) c.yield(i * i);
}
void thrower(Co &c) {
  for (int i = 0; i < 3; i++) {
    try {
      std::unique_ptr<int> held(new int(i));
      c.yield(i);
      if (i != 1) throw std::runtime_error("from a coroutine, " + std::to_string(*held));
      c.yield(100);
    } catch (const std::runtime_error &e) {
      c.yield((int64_t) strlen(e.what()) + e.what()[18] - '0');
    }
  }
}
void jumper(Co &c) {
  static thread_local jmp_buf env;
  volatile int n = 0;
  if (setjmp(env) < 3) {
    n = n + 1;
    c.yield(n);
    longjmp(env, n);
  }
  c.yield(1000 + n);
}
void abandoned(Co &c) {
  std::string s(100, 'x');
  for (;;) c.yield((int64_t) s.size());
}

void coroutines(void (*line)(const char *fmt, ...)) {
  std::string s;
  Co g(generator);
  while (g.resume(), !g.done) s += std::to_string(g.value) + " ";
  line("coroutine: %s", s.c_str());

  std::vector<std::unique_ptr<Co>> many;
  int64_t sum = 0;
  for (int i = 0; i < 60; i++) many.emplace_back(new Co([](Co &c) { c.value = deep(c, 100 + (int) c.value, 0.5); c.yield(c.value); }));
  for (int i = 0; i < 60; i++) many[i]->value = i, sum += many[i]->resume();
  for (int i = 59; i >= 0; i--) sum = sum * 3 % 1000003 + many[i]->resume();
  line("60 coroutines, each parked 100 to 159 calls down: %lld", (long long) sum);
  for (auto &c : many) c->resume();

  s.clear();
  Co t(thrower);
  while (t.resume(), !t.done) s += std::to_string(t.value) + " ";
  line("exceptions inside: %s", s.c_str());
  s.clear();
  Co j(jumper);
  while (j.resume(), !j.done) s += std::to_string(j.value) + " ";
  line("longjmp inside: %s", s.c_str());

  static pthread_t thread;
  thread = pthread_self(), mine = 41, errno = 7;
  Co same([](Co &c) { c.yield((pthread_self() == thread) * 100 + mine++ + errno); });
  long long seen = same.resume();
  line("same thread inside: %lld, then %d", seen, mine);

  sum = 0;
  Co again(abandoned);
  for (int i = 0; i < 3000; i++) again.begin(abandoned), sum += again.resume() + again.resume();
  line("3000 left suspended on one stack: %lld", (long long) sum);

  alignas(16) static thread_local uint64_t area[8192];
  uint64_t *frame = area + 8192 - 14;
  memset(frame, 0, 14 * 8);
  frame[12] = (uint64_t) (uintptr_t) &jumped;
  void *other = frame;
  s.clear();
  for (int i = 0; i < 5; i++) other = co_jump(other), s += std::to_string(jump_value) + " ";
  line("stack given in a register: %s", s.c_str());

  line("SP moved by a helper: %ld %ld", co_lower(64), co_lower(4096));

  Co outer([](Co &c) {  // one started from another, which is switched away from meanwhile
    Co inner(generator);
    while (inner.resume(), !inner.done) c.yield(inner.value + 10);
  });
  s.clear();
  while (outer.resume(), !outer.done) s += std::to_string(outer.value) + " ";
  line("nested: %s", s.c_str());
}
}  // namespace

void fiber_report(void (*line)(const char *fmt, ...)) {
  std::thread(coroutines, line).join();
  int64_t sums[4] = {};
  std::vector<std::thread> threads;
  for (auto &sum : sums)
    threads.emplace_back([&sum] {
      Co a(generator), b([](Co &c) { for (int i = 0; i < 1000; i++) c.yield(i); });
      for (int i = 0; i < 4; i++) sum += a.resume();
      for (int i = 0; i < 1000; i++) sum += b.resume();
    });
  for (auto &t : threads) t.join();
  line("in 4 threads: %lld %lld %lld %lld", (long long) sums[0], (long long) sums[1], (long long) sums[2], (long long) sums[3]);
}

// For the timings: n switches to another stack and back.
extern "C" uint64_t co_spin(uint64_t n) {
  uint64_t sum = 0;
  std::thread([&] {
    Co c([](Co &c) { for (;;) c.yield(1); });
    for (uint64_t i = 0; i < n; i++) sum += (uint64_t) c.resume();
  }).join();
  return sum;
}
