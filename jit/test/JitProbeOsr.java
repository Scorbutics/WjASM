import java.util.*;

/**
 * Loops entered once, which the interpreter leaves for compiled code while they run (on-stack replacement,
 * jit_policy.inline.hpp): each case is called once, so its method is never compiled before its loop is running.
 * jit/test/jvm.sh compares the answers with the host JVM's. With the argument "snap" the program also takes a
 * snapshot while one thread is in such a loop, one waits inside one, and main is in one (jit/test/snap.sh).
 */
public class JitProbeOsr {
  static final int N = 30_000;
  interface Case { Object run() throws Throwable; }
  static void run(String name, Case c) {
    Object v;
    try { v = c.run(); } catch (Throwable t) { v = trace(t); }
    System.out.println(name + " " + v);
  }
  /** An exception, and where it says it was thrown, as far as this class. */
  static String trace(Throwable t) {
    StringBuilder b = new StringBuilder(t.getClass().getName() + ": " + t.getMessage());
    for (StackTraceElement e : t.getStackTrace())
      if (e.getClassName().equals("JitProbeOsr") && !e.getMethodName().startsWith("lambda")) b.append(" at ").append(e.getMethodName()).append(':').append(e.getLineNumber());
    return b.toString();
  }

  // Every kind of local, live in the loop, arguments and not, a slot used again as another kind.
  static String kinds(int a, long b, float c, double d, Object e, boolean z, byte y, char x, short s) {
    { long gone = b * 3; if (gone == 5) return "no"; }
    int i = 0, sum = a; long wide = b; float real = c; double fine = d; String str = "s"; int[] arr = {1, 2, 3}; Object nothing = null;
    do {
      sum = sum * 31 + i; wide = wide * 1234567 + sum; real = real * 0.5f + i; fine = fine / 3 + wide; arr[i % 3] += sum;
      z = !z; y++; x += 3; s -= 7;
      if (i % 10_000 == 0) { str += i; nothing = nothing == null ? e : null; }
    } while (++i < N);
    return sum + " " + wide + " " + real + " " + fine + " " + str + " " + Arrays.toString(arr) + " " + nothing + " " + e + " " + z + y + (int) x + s + a + b;
  }
  static int ints() { int s = 0; for (int i = 0; i < N; i++) s += i ^ (s << 3); return s; }
  static long longs() { long s = 1; for (long i = 0; i < N; i++) s = s * 31 + (i >>> 2); return s; }
  static float floats() { float s = 1; for (float i = 0; i < N; i++) s = s * 0.75f + i; return s; }
  static double doubles() { double s = 1; for (int i = 0; i < N; i++) s = Math.max(s * 0.75, i) + 0.1; return s; }
  static boolean bool() { boolean s = false; for (int i = 0; i < N + 1; i++) s = !s; return s; }
  static byte bytes() { byte s = 1; for (int i = 0; i < N; i++) s = (byte) (s * 7 + i); return s; }
  static char chars() { char s = 1; for (int i = 0; i < N; i++) s = (char) (s * 7 + i); return s; }
  static short shorts() { short s = 1; for (int i = 0; i < N; i++) s = (short) (s * 7 + i); return s; }
  static void nothing(int[] to) { for (int i = 0; i < N; i++) to[0] += i; }
  static Object object() { Object s = null; for (int i = 0; i < N; i++) if (i % 9_999 == 0) s = s + ":" + i; return s; }
  // A loop at the method's first bytecode.
  static int first(int i) { do { i = i * 3 + 1; } while (i % 100_003 != 0); return i; }

  // Values below the loop on the expression stack: the first arguments of the concatenation.
  static String beside(int k) {
    return k + ":" + (k * 3L) + switch (k) { default -> { int s = 0; for (int i = 0; i < N; i++) s += i % k; yield s; } } + "." + (k * 0.5);
  }

  // References that move under collections while the loop runs, before and after it is compiled.
  static class Node { Node next; int v; String s; Node(Node next, int v) { this.next = next; this.v = v; s = "n" + v; } }
  static String moving() {
    Node head = new Node(null, -1), keep = head; Object[] many = new Object[64]; long sum = 0;
    for (int i = 0; i < N; i++) {
      Node n = new Node(null, i);
      if (i % 100 == 0) { head.next = n; head = n; }
      many[i & 63] = new int[] {i, i + 1};
      sum += ((int[]) many[i * 7 & 63] == null ? 0 : ((int[]) many[i * 7 & 63])[1]) + n.s.length();
      if (i % 2_500 == 0) System.gc();
    }
    int count = 0;
    for (Node n = keep; n != null; n = n.next) { count++; sum += n.v + n.s.hashCode(); }
    return count + " " + sum + " " + head.s;
  }

  // Exceptions: thrown in the loop and caught in it, caught outside it, in a caller, in a finally.
  static int bad(int i) { if (i % 1000 == 999) throw new IllegalStateException("bad " + i); return i; }
  static String caught() {
    int sum = 0, times = 0; String last = "";
    for (int i = 0; i < N; i++) {
      try { sum += bad(i); int[] a = new int[2]; a[i % 3] = i; sum += a[i % 2]; }
      catch (IllegalStateException e) { times++; last = e.getMessage(); }
      catch (ArrayIndexOutOfBoundsException e) { times += 2; }
      finally { sum ^= i; }
    }
    return sum + " " + times + " " + last;
  }
  static int outside(Object[] a) {
    int i = 0;
    try { for (; ; i++) a[i % N].hashCode(); }
    catch (NullPointerException e) { return i + e.getStackTrace()[0].getLineNumber(); }
  }
  static int through(int[] a) { int s = 0; for (int i = 0; ; i++) s += a[i]; }
  static int divided() { int s = 0; for (int i = N; ; i--) s += 100_000_000 / i; }
  static int cast(Object o) { int s = 0; for (int i = 0; ; i++) { if (i == N) o = "text"; s += (Integer) o; } }
  static int nested(int depth) { int s = 0; for (int i = 0; i < 6_000; i++) s += i; return s + nested(depth + 1) ; }
  static String overflow() { try { return "" + nested(0); } catch (StackOverflowError e) { return "overflow"; } }

  // Loops in loops, one after another, left and gone on with by label, and a loop reached again and again.
  static String nest() {
    long sum = 0; int skipped = 0;
    outer:
    for (int i = 0; i < 300; i++) {
      for (int j = 0; j < 300; j++) {
        if (j == i + 5) { skipped++; continue outer; }
        for (int k = 0; k < 3; k++) sum += i * j + k;
        if (sum == Long.MIN_VALUE) break outer;
      }
      sum ^= i;
    }
    for (int i = 0; i < N; i++) sum += i & 5;
    int w = 0; while (w < N) { w += 1 + (int) (sum & 1); sum++; }
    return sum + " " + skipped + " " + w;
  }
  static String dispatch() {
    int state = 0, n = 0; long sum = 0;
    while (true) {
      switch (state) {
        case 0: state = 2; continue;
        case 1: sum += n; state = n % 3 == 0 ? 0 : 2; continue;
        case 2: if (++n > N) return n + " " + sum; state = n % 7 == 0 ? 100_000 : 1; continue;
        default: sum -= 3; state = 1;
      }
    }
  }
  /** The method is compiled by its calls while its first activation is still in its own loop. */
  static int again(int depth) {
    int s = 0;
    for (int i = 0; i < 5_000; i++) if (depth == 0) s += again(1 + i % 2); else if (i > 3) break;
    for (int i = 0; i < 5_000; i++) s += i & depth;
    for (int i = 0; depth == 0 && i < 9_000; i++) s ^= i;
    return s;
  }

  // Monitors: the loop in a synchronized block, blocks in the loop, two objects, the same one twice, in a method
  // that is synchronized, and an exception that leaves them. Each ends by asking whether another thread can lock.
  static final Object L = new Object(), M = new Object();
  static boolean free(Object... locks) throws InterruptedException {
    boolean[] ok = {false};
    Thread t = new Thread(() -> { for (Object l : locks) synchronized (l) { ok[0] = true; } });
    t.setDaemon(true); t.start(); t.join(5_000);
    return ok[0] && !t.isAlive();
  }
  static int held() { int s = 0; synchronized (L) { for (int i = 0; i < N; i++) s += i ^ s; } return s; }
  static int taken() { int s = 0; for (int i = 0; i < N; i++) synchronized (L) { s += i ^ s; synchronized (M) { s++; synchronized (L) { s--; } } } return s; }
  static int both() {
    int s = 0;
    synchronized (L) { for (int i = 0; i < N; i++) { synchronized (M) { s += i; } if (i % 5_000 == 0) synchronized (L) { s ^= i; } } }
    return s;
  }
  // Deeper than ever before the switch: the frame, the interpreter's, has no slot for these locks yet. Nested, the
  // same one again, and thrown out of; then left by an exception with all of them held.
  static int deeper(int throwAt) {
    int s = 0; int[] a = {0};
    synchronized (L) {
      for (int i = 0; i < N; i++) {
        s += i ^ s;
        if (i < N / 2) continue;
        try {
          synchronized (M) { synchronized (L) { synchronized (a) { synchronized (M) {
            s ^= i;
            if (i == throwAt) a[1] = i;
            if (i % 100 == 7) s += bad(i / 100 * 1000 + 999);
          } } } }
        } catch (IllegalStateException e) { s += e.getMessage().length(); }
        s += Thread.holdsLock(M) || Thread.holdsLock(a) ? 1_000_000 : 1;
      }
    }
    return s;
  }
  static synchronized int method() { int s = 0; for (int i = 0; i < N; i++) s += i ^ s; return s; }
  synchronized int instance() { int s = 0; for (int i = 0; i < N; i++) { s += i ^ s; if (s == 77) return 1; } return s; }
  static int leaves() { synchronized (L) { int s = 0; for (int i = 0; ; i++) synchronized (M) { s += bad(i / 20) ; } } }
  static synchronized int methodLeaves() { int s = 0; for (int i = 0; ; i++) s += bad(i / 20); }
  static int counter;
  static int threads() throws InterruptedException {
    counter = 0;
    Thread[] ts = new Thread[4];
    for (int k = 0; k < ts.length; k++) (ts[k] = new Thread(() -> { for (int i = 0; i < 20_000; i++) synchronized (L) { counter++; } })).start();
    for (Thread t : ts) t.join();
    return counter;
  }

  // A loop with no call in it: collections must be able to stop it, and the other threads go on.
  static volatile boolean stop;
  static volatile long turns;
  static String spinning() throws InterruptedException {
    stop = false;
    long[] seen = new long[3];
    Thread[] ts = new Thread[3];
    for (int k = 0; k < 3; k++) {
      int me = k;
      Object mine = "thread " + k;
      (ts[k] = new Thread(() -> { long n = 0; Object o = mine; while (!stop) { n++; if (o == null) return; } seen[me] = n > 0 && o == mine ? 1 : 2; })).start();
    }
    for (int i = 0; i < 20; i++) { System.gc(); Thread.sleep(5); }
    stop = true;
    for (Thread t : ts) t.join();
    return Arrays.toString(seen);
  }
  /** The same, never compiled: its method is too rarely round its loop when the first collection comes. */
  static String slow() throws InterruptedException {
    stop = false;
    Thread t = new Thread(() -> { while (!stop) {} });
    t.start(); System.gc(); stop = true; t.join();
    return "collected";
  }
  static long veryLong() { long s = 0; for (int i = 0; i < 20_000_000; i++) s += i ^ (s >> 3); return s; }

  // ---- with a snapshot taken in the middle
  static volatile int at;
  static final Object GATE = new Object();
  static boolean open;
  static String waits() throws InterruptedException {  // parks in Object.wait, in a loop it entered long before
    long sum = 0; double part = 0.5; Object mine = new String("mine"); String log = ""; long[] sums = {0};
    synchronized (GATE) {
      for (int i = 0; i < 3 * N; i++) {
        sum += i; part += i / 7.0;
        // Its locks: held when the snapshot is taken, and more of them than the frame had room for at the switch.
        if (i == N) synchronized (mine) { synchronized (GATE) { synchronized (sums) { sums[0] = sum; } } }
        if (i == 2 * N) synchronized (mine) { synchronized (GATE) { synchronized (sums) {
          at++; while (!open) GATE.wait(); log += i + (Thread.holdsLock(mine) && Thread.holdsLock(sums) ? " held " : " lost ") + sums[0];
        } } }
      }
    }
    return sum + " " + part + " " + mine + " " + log + " " + Thread.holdsLock(mine) + Thread.holdsLock(sums) + Thread.holdsLock(GATE);
  }
  static String spins() {  // is stopped wherever it is
    long n = 0, odd = 0; int[] a = {1, 2, 3}; float f = 2;
    while (!stop) { n++; odd += n & 1; f = -f; if (n == N) at++; }
    return (odd == (n + 1) / 2) + " " + (f == (n % 2 == 0 ? 2f : -2f)) + " " + a[2];
  }
  static String snapshot(boolean take) throws Exception {
    stop = false; open = false; at = 0;
    String[] said = new String[2];
    Thread w = new Thread(() -> { try { said[0] = waits(); } catch (InterruptedException e) { said[0] = "interrupted"; } });
    Thread s = new Thread(() -> said[1] = spins());
    w.start(); s.start();
    while (at < 2) Thread.sleep(5);
    if (take) System.loadLibrary("snap");  // the spinning thread parks at its loop's poll: nothing else stops it
    long sum = 0; int restored = -1; Object kept = new StringBuilder("kept");
    for (int i = 0; i < N; i++) { sum += i * 3L; if (i == N - 1000 && take) restored = Snap.take(); }
    if (take) System.out.println("Snap.take() = " + restored);
    System.gc();
    Thread.sleep(20);
    synchronized (GATE) { open = true; GATE.notifyAll(); }
    stop = true;
    w.join(); s.join();
    return sum + " " + kept + " | " + said[0] + " | " + said[1];
  }

  public static void main(String[] args) throws Exception {
    if (args.length > 0) { System.out.println("osr " + snapshot(args[0].equals("snap"))); return; }
    run("kinds", () -> kinds(7, 1L << 40, 1.5f, -2.25, "obj", true, (byte) 3, 'x', (short) -9));
    run("ints", () -> ints()); run("longs", () -> longs()); run("floats", () -> floats()); run("doubles", () -> doubles());
    run("bool", () -> bool()); run("bytes", () -> bytes()); run("chars", () -> (int) chars()); run("shorts", () -> shorts());
    int[] to = {5};
    run("nothing", () -> { nothing(to); return to[0]; });
    run("object", () -> object()); run("first", () -> first(7)); run("beside", () -> beside(11));
    run("moving", () -> moving());
    run("caught", () -> caught());
    Object[] some = new Object[N]; Arrays.fill(some, 0, N - 5, "x");
    run("outside", () -> outside(some)); run("through", () -> through(new int[N])); run("divided", () -> divided());
    run("cast", () -> cast(5)); run("overflow", () -> overflow());
    run("nest", () -> nest()); run("dispatch", () -> dispatch()); run("again", () -> again(0));
    run("held", () -> held() + " " + free(L)); run("taken", () -> taken() + " " + free(L, M)); run("both", () -> both() + " " + free(L, M));
    run("deeper", () -> deeper(-1) + " " + free(L, M)); run("deeper leaves", () -> deeper(N - 5)); run("deeper freed", () -> free(L, M));
    run("method", () -> method() + " " + free(JitProbeOsr.class));
    JitProbeOsr o = new JitProbeOsr();
    run("instance", () -> o.instance() + " " + free(o));
    run("leaves", () -> leaves()); run("leaves freed", () -> free(L, M));
    run("methodLeaves", () -> methodLeaves()); run("methodLeaves freed", () -> free(JitProbeOsr.class));
    run("threads", () -> threads());
    run("slow", () -> slow()); run("spinning", () -> spinning()); run("veryLong", () -> veryLong());
    run("snapshot not taken", () -> snapshot(false));
  }
}
