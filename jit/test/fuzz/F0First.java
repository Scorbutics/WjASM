/**
 * One shape a process, and that shape the first thing the JIT ever compiles (-Djit.only=F0First, and what runs
 * before it is too cool to be): what an engine sets up at its first method, or takes from it, is wrong only here.
 *   java FirstRun <shape>
 */
public class F0First {
  interface I { int f(int i); default int g(int i) { return f(i) + 1; } }
  static class A implements I { int x = 3; Object o; public int f(int i) { return x + i; } int v(int i) { return i - x; } synchronized int s(int i) { return x ^ i; } }
  static final class B extends A { public int f(int i) { return x * i; } int v(int i) { return super.v(i) * 2; } }
  static I[] is = {new A(), new B(), i -> i * 5}; static A[] as = {new A(), new B()}; static A keep; static Object[] objects = new Object[4]; static int[] ints = {1, 2, 3, 4}; static volatile int vol; static int plain; static final Object LOCK = new Object();
  static final java.util.concurrent.atomic.AtomicInteger AI = new java.util.concurrent.atomic.AtomicInteger();
  static int sub(int i) { return i * 7; } static synchronized int locked(int i) { return ++plain + i; } static int rec(int n) { return n == 0 ? 0 : 1 + rec(n - 1); }
  static int s0(int i) { return is[i % 3].f(i); }
  static int s1(int i) { return is[0].f(i); }
  static int s2(int i) { return is[i & 1].g(i); }
  static int s3(int i) { return as[i & 1].v(i); }
  static int s4(int i) { return as[0].v(i); }
  static int s5(int i) { return sub(i) + rec(i % 9); }
  static int s6(int i) { return locked(i); }
  static int s7(int i) { return as[i & 1].s(i); }
  static int s8(int i) { synchronized (LOCK) { return i + 1; } }
  static int s9(int i) { keep = new A(); keep.o = new int[i & 7]; return ((int[]) keep.o).length; }
  static int s10(int i) { return new int[i][2].length + new long[i & 3].length; }
  static int s11(int i) { objects[i & 3] = "s" + i; return objects[i & 3].hashCode(); }
  static int s12(int i) { return ints[i % 5 == 4 ? 7 : i & 3]; }
  static int s13(int i) { Object o = i % 2 == 0 ? as[0] : "no"; return ((A) o).x; }
  static int s14(int i) { Object o = is[i % 3]; return o instanceof A a ? a.x : o instanceof B ? 2 : 1; }
  static int s15(int i) { vol = i; return AI.addAndGet(vol); }
  static int s16(int i) { java.util.function.IntUnaryOperator f = k -> k + i; return f.applyAsInt(2); }
  static int s17(int i) { return Thread.currentThread() == null ? 0 : LOCK.hashCode() == System.identityHashCode(LOCK) ? i : -1; }
  static int s18(int i) { int x = 0; for (int k = 0; k < 40; k++) x += k ^ i; return x; }
  static int s19(int i) { System.arraycopy(ints, i & 1, ints, i & 1, 3 + (i % 7 == 0 ? 1 : 0)); return ints[3]; }
  static int s20(int i) { return i / (i % 6) + Integer.bitCount(i) + (int) Math.sqrt(i) + Math.max(i, 9); }
  static int s21(int i) { throw new IllegalStateException("t" + i); }
  static int s22(int i) { return ((I) (i % 4 == 0 ? null : is[2])).f(i); }
  static int s23(int i) { plain += i; ints[i & 3] = plain; return as[1].x + plain; }
}

/** Not named F0First..., so not compiled. */
class FirstRun {
  static int run(int shape, int i) {
    return switch (shape) { case 0 -> F0First.s0(i); case 1 -> F0First.s1(i); case 2 -> F0First.s2(i); case 3 -> F0First.s3(i); case 4 -> F0First.s4(i); case 5 -> F0First.s5(i); case 6 -> F0First.s6(i); case 7 -> F0First.s7(i); case 8 -> F0First.s8(i); case 9 -> F0First.s9(i); case 10 -> F0First.s10(i); case 11 -> F0First.s11(i); case 12 -> F0First.s12(i); case 13 -> F0First.s13(i); case 14 -> F0First.s14(i); case 15 -> F0First.s15(i); case 16 -> F0First.s16(i); case 17 -> F0First.s17(i); case 18 -> F0First.s18(i); case 19 -> F0First.s19(i); case 20 -> F0First.s20(i); case 21 -> F0First.s21(i); case 22 -> F0First.s22(i); default -> F0First.s23(i); };
  }
  public static void main(String[] a) {
    int shape = Integer.parseInt(a[0]); Rt.H h = new Rt.H();
    for (int i = 1; i < 120; i++) { try { h.v(run(shape, i)); h.v(run(shape, i + 1)); } catch (RuntimeException e) { h.v(e.getClass().getName()); h.v(Rt.H.known(e, e.getMessage())); h.v(e.getStackTrace()[0].getMethodName()); } }
    Rt.line("F0.first" + shape + " " + Long.toHexString(h.h)); Rt.line("end");
  }
}
