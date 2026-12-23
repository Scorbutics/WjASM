/**
 * Calls whose usual callee is compiled in their place, through a snapshot: threads parked in the ordinary call such a site
 * makes for another class, and calls that met their classes before the snapshot and are compiled after it, in the
 * process that goes on. jit/test/snap.sh compares with a plain run.
 */
public class JitSnapReceivers {
  static final Object GATE = new Object();
  static boolean go = true;
  static int waiting;
  interface Op { int f(int k); }
  static class Add implements Op { int n = 1; public int f(int k) { n += k & 1; return n + k; } }
  static class Not implements Op { public int f(int k) { return ~k; } }
  static class Park implements Op {
    public int f(int k) {
      synchronized (GATE) {
        waiting++; GATE.notifyAll();
        while (!go) try { GATE.wait(); } catch (InterruptedException e) { throw new RuntimeException(e); }
      }
      if (k < 0) throw new IllegalStateException("k" + k);
      return k * 3;
    }
  }
  static abstract class Shape { abstract int area(int k); }
  static class Square extends Shape { int area(int k) { return k * k; } }
  static class Strip extends Shape { Op op = new Park(); int area(int k) { return op.f(k) + 1; } }

  static int first(Op o, int k) { return o.f(k) + 1; }
  static int nested(Op o, int k) { int a = k * 7; return first(o, k) * 2 + a; }
  static int shape(Shape s, int k) { return s.area(k) - 1; }
  // Met before the snapshot, compiled after it: each its own call.
  static int later1(Op o, int k) { return o.f(k) ^ 5; }
  static int later2(Shape s, int k) { return s.area(k) + 2; }
  static int later3(Object o, int k) { return o.hashCode() + k; }

  static String of(int i) {
    try {
      return "" + switch (i & 3) { case 0 -> first(new Park(), i); case 1 -> nested(new Park(), i); case 2 -> shape(new Strip(), i); default -> nested(new Park(), -i); };
    } catch (IllegalStateException e) { return e.getMessage() + " in " + e.getStackTrace()[0].getMethodName() + " " + e.getStackTrace()[1].getMethodName() + " " + e.getStackTrace()[2].getMethodName(); }
  }
  static int late(int from, int to, Op o, Shape s, Object h) {
    int t = 0;
    for (int k = from; k < to; k++) t = t * 31 + later1(o, k) + later2(s, k) * 3 + later3(h, k) * 5;
    return t;
  }
  public static void main(String[] args) throws Exception {
    Op add = new Add(); Shape square = new Square(); int warm = 0;
    for (int k = 0; k < 6000; k++) warm = warm * 31 + nested(add, k) + shape(square, k);
    int before = late(0, 18, add, square, "h");  // seen, and too few to be compiled
    go = false; waiting = 0;
    int n = 8;
    String[] said = new String[n]; Thread[] t = new Thread[n];
    for (int i = 0; i < n; i++) { int k = i; t[k] = new Thread(() -> said[k] = of(k)); t[k].start(); }
    synchronized (GATE) { while (waiting < n) GATE.wait(); }
    if (args.length > 0) { System.loadLibrary("snap"); System.out.println("Snap.take() = " + Snap.take()); }
    synchronized (GATE) { go = true; GATE.notifyAll(); }
    for (int i = 0; i < n; i++) { t[i].join(20000); System.out.println("thread " + i + ": " + said[i]); }
    System.out.println("after " + warm + " " + before);
    System.out.println("after " + late(0, 6000, add, square, "h"));
    System.gc();
    System.out.println("after " + late(0, 3000, new Not(), new Strip(), 7) + " " + late(0, 300, add, square, "h"));
    int again = 0;
    for (int k = 0; k < 3000; k++) again = again * 31 + nested(k % 3 == 0 ? add : new Not(), k) + shape(k % 5 == 0 ? new Strip() : square, k);
    System.out.println("after " + again);
    System.exit(0);
  }
}
