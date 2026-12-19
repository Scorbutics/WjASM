// For test/stack.sh: what compilers make. leave_*: must be reported; stay_*: must not.
#include <alloca.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdexcept>
#define X extern "C" __attribute__((noinline, visibility("default")))
X void use(volatile void *p, int n) { if (n) *(volatile char *) p = (char) n; }
X long other_stack(void *, long) ;
X long other_stack(void *p, long n) { use(p, (int) n); return n; }

// A coroutine library that copies stacks writes its switch inside a C function.
X int leave_c_shifted(void *target) {
  void *fp;
  long *at, diff;
  __asm__ volatile("" ::: "x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27", "x28", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15");
  __asm__ volatile("str x29, %0" : "=m"(fp));
  __asm__("mov %0, sp" : "=r"(at));
  if (!(diff = other_stack(target, (long) at))) return 1;
  __asm__ volatile("add sp, sp, %0\n add x29, x29, %0\n" : : "r"(diff));
  other_stack(target, 0);
  __asm__ volatile("ldr x29, %0" : : "m"(fp));
  __asm__ volatile("" ::: "x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27", "x28", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15");
  return 0;
}
X int stay_array(int n) {
  volatile char a[n];
  for (int i = 0; i < n; i++) a[i] = (char) i;
  return a[n / 2];
}
X int stay_array_loop(int n) {
  int s = 0;
  for (int i = 1; i < n; i++) {
    volatile int a[i];
    use(a, i);
    if (i == 7) continue;
    { volatile long b[a[0] & 15]; use(b, 1); if (n == 99) return s; }
    s += a[0];
  }
  return s;
}
X int stay_array_table(int k, int n) {
  volatile int *a = (volatile int *) alloca((size_t) n);
  use(a, n);
  switch (k) {
    case 0: use(a, 3); break;
    case 1: use(a + 1, 5); return a[1];
    case 2: a = (volatile int *) alloca((size_t) a[0]); use(a, 8); break;
    case 3: other_stack((void *) a, 4); break;
    case 4: return (int) other_stack((void *) a, 9);
    case 5: a[0] = 1; break;
    case 6: use(a, 77); use(a, 78); break;
  }
  return a[0];
}
X int stay_array_goto(const uint8_t *p, int n) {  // an interpreter's loop
  static void *const to[] = {&&add, &&sub, &&grow, &&end};
  volatile int *a = (volatile int *) alloca((size_t) n);
  int s = 0;
  goto *to[*p++];
add: s += a[0]; goto *to[*p++];
sub: s -= 3; use(a, s); goto *to[*p++];
grow: a = (volatile int *) alloca((size_t) s); use(a, s); goto *to[*p++];
end: return s;
}
X int stay_array_catch(int n) {
  volatile char *a = (volatile char *) alloca((size_t) n);
  try {
    use(a, n);
    if (a[0] == 3) throw std::runtime_error("x");
    return (int) other_stack((void *) a, n);
  } catch (const std::exception &e) {
    volatile char b[a[0] + 1];
    use(b, 1);
    return b[0];
  }
}
X int stay_aligned_array(int n) {
  alignas(128) volatile char a[256];
  volatile char b[n];
  use(a, n), use(b, n);
  return a[1] + b[0];
}
X int stay_setjmp(int n) {
  jmp_buf env;
  volatile char *a = (volatile char *) alloca((size_t) n);
  if (setjmp(env)) return a[0];
  use(a, n);
  longjmp(env, 1);
}
