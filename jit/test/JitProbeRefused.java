/**
 * Threads that have a compiled caller's code and were refused its callees' (WJASM_JIT_REFUSE_OTHERS, jit/test/jvm.sh): the
 * callee is interpreted under compiled frames, and throws, collects and is asked for its stack from there.
 */
public class JitProbeRefused {
  static abstract class Step {
    abstract int go(Object held, int[] a, int k);
    /** Too large, and with a handler: never compiled in its caller's place. */
    int work(int n, Object held, int[] a, int k) {
      int t = n;
      try { for (int i = 0; i < a.length; i++) t = t * 31 + a[i] * n + (t >>> 7) + held.hashCode() % 13; } catch (ArithmeticException e) { t = -1; }
      if ((k & 1023) == 1023) {
        Object[] junk = new Object[200];
        for (int i = 0; i < junk.length; i++) junk[i] = new int[300];
        t += new Throwable().getStackTrace().length + junk.length;
      }
      if (k == 5000 + n) throw new IllegalStateException("k" + k + " " + held);
      return t;
    }
  }
  static class S0 extends Step { int go(Object h, int[] a, int k) { return work(1, h, a, k) + a[0]; } }
  static class S1 extends Step { int go(Object h, int[] a, int k) { int r = 0; for (int i = 0; i < 2; i++) r += work(2, h, a, k) + i; return r; } }
  static class S2 extends Step { int go(Object h, int[] a, int k) { int r = 0; for (int i = 0; i < 2; i++) r ^= work(3, h, a, k) + i; return r; } }
  static class S3 extends Step { synchronized int go(Object h, int[] a, int k) { int r = 0; for (int i = 0; i < 2; i++) r -= work(4, h, a, k) + i; return r; } }
  static class S4 extends Step { int go(Object h, int[] a, int k) { int r = 1; for (int i = 0; i < 2; i++) r *= work(5, h, a, k) + i; return r; } }
  static class S5 extends Step { int go(Object h, int[] a, int k) { int r = 5; for (int i = 0; i < 2; i++) r = r * 3 + work(6, h, a, k) + i; return r; } }
  static class S6 extends Step { int go(Object h, int[] a, int k) { int r = 6; for (int i = 0; i < 2; i++) r = r * 3 + work(7, h, a, k) + i; return r; } }
  static class S7 extends Step { int go(Object h, int[] a, int k) { int r = 7; for (int i = 0; i < 2; i++) r = r * 3 + work(8, h, a, k) + i; return r; } }
  static class S8 extends Step { int go(Object h, int[] a, int k) { int r = 8; for (int i = 0; i < 2; i++) r = r * 3 + work(9, h, a, k) + i; return r; } }
  static class S9 extends Step { int go(Object h, int[] a, int k) { int r = 9; for (int i = 0; i < 2; i++) r = r * 3 + work(10, h, a, k) + i; return r; } }
  static int inner(Step s, Object held, int[] a, int k) {
    int r = s.go(held, a, k);  // nothing before it that shows this frame to the VM: it is as compiled code left it
    String mine = "i" + (k & 3); return r + mine.length() + mine.charAt(1) + held.hashCode();
  }
  static int outer(Step s, int k) {
    int[] a = {k, k * 3, 7}; Integer held = 1000 + (k & 31);
    synchronized (a) {
      try { return inner(s, held, a, k) + a[1] + held; } catch (IllegalStateException e) {
        int depth = 0; for (StackTraceElement x : e.getStackTrace()) if (x.getClassName().startsWith("JitProbeRefused")) depth = depth * 131 + x.getMethodName().hashCode() + x.getLineNumber();
        return e.getMessage().hashCode() + depth + held;
      }
    }
  }
  static final Step[] STEPS = {new S0(), new S1(), new S2(), new S3(), new S4(), new S5(), new S6(), new S7(), new S8(), new S9()};
  static int run(int from, int to, int n) { int t = 0; for (int k = 0; k < n; k++) t = t * 7 + outer(STEPS[from + k % (to - from)], k); return t; }

  public static void main(String[] args) throws Exception {
    for (int s = 0; s < STEPS.length; s++) System.out.println("main " + s + " " + run(s, s + 1, 6000));  // one more callee compiled, after its callers
    for (int s = 0; s < STEPS.length; s++) {  // now: the first thread refused ends all compiling
      int[] got = new int[3]; Thread[] t = new Thread[3];
      for (int i = 0; i < 3; i++) { int me = i, to = s + 1; t[i] = new Thread(() -> got[me] = run(0, to, 5500 + me * 100)); t[i].start(); }
      for (Thread x : t) x.join();
      System.out.println("threads " + s + " " + java.util.Arrays.toString(got));
    }
  }
}
