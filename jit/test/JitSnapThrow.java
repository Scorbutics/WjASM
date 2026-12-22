/**
 * Threads parked for a snapshot in a call of a synchronized compiled method, or with a monitor held, that the call then
 * leaves by an exception: in the process that goes on, every lock is free again. jit/test/snap.sh compares with a plain run.
 */
public class JitSnapThrow {
  static final Object GATE = new Object();
  static boolean go = true;
  static int waiting;
  static int park(int x) {
    synchronized (GATE) {
      waiting++; GATE.notifyAll();
      while (!go) try { GATE.wait(); } catch (InterruptedException e) { throw new RuntimeException(e); }
    }
    if (x < 0) throw new IllegalStateException("t" + x);
    return x;
  }
  int k = 3;
  synchronized int one(int x) { int r = park(x); return r + k; }
  synchronized int two(int x, JitSnapThrow other) { return other.one(x) * 2 + k; }  // through two of them
  synchronized int again(int x, int depth) { return depth == 0 ? park(x) : again(x, depth - 1) + depth; }  // held several times
  static synchronized int shared(int x) { return park(x) + 1; }
  int block(int x) { synchronized (this) { return park(x) + k; } }
  synchronized int caught(int x) { try { return park(x); } catch (ArithmeticException e) { return -1; } }  // another's handler
  static String of(int kind, int x, JitSnapThrow o, JitSnapThrow p) {
    String r;
    try {
      r = "" + switch (kind) {
        case 0 -> o.one(x); case 1 -> o.two(x, p); case 2 -> o.again(x, 5); case 3 -> shared(x); case 4 -> o.block(x); default -> o.caught(x);
      };
    } catch (IllegalStateException e) { r = e.getMessage() + " in " + e.getStackTrace()[1].getMethodName(); }
    return r + " " + Thread.holdsLock(o) + Thread.holdsLock(p) + Thread.holdsLock(JitSnapThrow.class);
  }
  static boolean free(Object lock) throws InterruptedException {
    Thread t = new Thread(() -> { synchronized (lock) { lock.notifyAll(); } });
    t.setDaemon(true); t.start(); t.join(5000);
    return !t.isAlive();
  }
  public static void main(String[] args) throws Exception {
    for (int i = 0; i < 3000; i++) of(i % 6, i % 9 < 2 ? -1 : i, new JitSnapThrow(), new JitSnapThrow());
    go = false; waiting = 0;
    int n = 8;  // the six kinds that throw, and two that return
    String[] said = new String[n]; JitSnapThrow[] o = new JitSnapThrow[n], p = new JitSnapThrow[n]; Thread[] t = new Thread[n];
    for (int i = 0; i < n; i++) {
      int k = i; o[k] = new JitSnapThrow(); p[k] = new JitSnapThrow();
      t[k] = new Thread(() -> said[k] = of(k % 6, k < 6 ? -5 - k : k, o[k], p[k]));
      t[k].start();
    }
    synchronized (GATE) { while (waiting < n) GATE.wait(); }
    if (args.length > 0) { System.loadLibrary("snap"); System.out.println("Snap.take() = " + Snap.take()); }
    synchronized (GATE) { go = true; GATE.notifyAll(); }
    for (int i = 0; i < n; i++) { t[i].join(20000); System.out.println("thread " + i + ": " + said[i] + ", free " + free(o[i]) + free(p[i])); }
    System.out.println("after " + free(JitSnapThrow.class));
    System.exit(0);
  }
}
