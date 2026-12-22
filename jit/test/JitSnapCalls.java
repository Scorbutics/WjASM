import java.util.*;
import java.util.function.*;

/**
 * Threads parked for a snapshot under compiled methods that call each other directly (bytecode_jit.hpp,
 * CALLS), with every kind of value in their locals and on their stacks, through every kind of call; then each returns
 * through them all, or throws and is caught half way. jit/test/snap.sh compares a run that a snapshot
 * interrupts, and that goes on in another process, with one that nothing does.
 */
public class JitSnapCalls {
  static final Object LOCK = new Object();
  static boolean go;
  static int waiting;
  interface Step { Object step(int depth, long j, double d, Object o); }
  static class Base implements Step {
    int seen;
    public Object step(int depth, long j, double d, Object o) {
      String mine = "m" + depth; float f = depth / 3f; byte b = (byte) j;
      Object r = next(this, depth, j + f, d) + "/" + stay(depth - 1, (short) j, b);
      seen++;
      return r + mine + o + j + d + f + b;
    }
    private int stay(int a, short s, byte b) { seen += a; return a * 1000 + s + b; }
  }
  static class Locked extends Base {
    @Override public synchronized Object step(int depth, long j, double d, Object o) {
      long wide = j * 3; Object r = super.step(depth, wide, d, o);
      return r + "L" + Thread.holdsLock(this) + (wide - j);
    }
    synchronized long count(int depth, long k) { long v = k * 7; rec(depth, this); return v + seen; }
  }
  static final Map<String, Object> RESULTS = new TreeMap<>();
  static Object next(Step s, int depth, double x, double d) {
    long before = (long) x; int[] a = {depth, 2};
    Object r;
    switch (depth % 6) {
      case 0: r = "" + sum(depth, before); break;
      case 1: { Supplier<Object> l = () -> s.step(depth - 1, before, d, "lambda"); r = l.get(); break; }
      case 2: r = s.step(depth - 1, before + 1, d * 2, "iface"); break;
      case 3: try { r = thrower(depth - 1, s); } catch (IllegalStateException e) { r = "caught " + e.getMessage() + e.getStackTrace()[0].getMethodName(); } break;
      case 4: r = new Locked().step(depth - 1, before, -d, a[0] + ""); break;
      default: r = new Locked().count(depth - 1, before); break;
    }
    return r + "" + a[0] + a[1] + before;
  }
  static Object thrower(int depth, Step s) { long keep = depth * 5L; rec(depth, s); if (keep > 0) throw new IllegalStateException("t" + keep); return s; }
  static Object rec(int depth, Step s) { return depth <= 0 ? park() : s.step(depth - 1, depth * 11L, depth / 7d, null); }
  static float sum(int depth, long k) { float half = k / 2f; Object p = depth <= 0 ? park() : rec(depth - 1, new Base()); return half + p.hashCode() % 100; }
  // Blocked at a synchronized method's lock, which main holds over the snapshot: an instance's and a class's, that return, that throw.
  static class Door {
    int through;
    synchronized long in(long j, String s) { through++; if (j % 3 == 2) throw new IllegalStateException(s + Thread.holdsLock(this)); return j * through / through + s.length(); }
    static synchronized double st(double d, Object o) { return d * 2 + o.hashCode() + (Thread.holdsLock(Door.class) ? 0.5 : 0); }
  }
  static Object blocked(Door door, int n) {
    int[] mine = {n}; String r = "b" + n; long before = n * 77L;
    try { r += n % 2 == 0 ? door.in(before, r) : Door.st(before, r); } catch (IllegalStateException e) { r += e.getMessage() + e.getStackTrace()[0].getMethodName(); }
    return r + mine[0] + before + Thread.holdsLock(door) + Thread.holdsLock(Door.class);
  }
  static Object park() {
    synchronized (LOCK) {
      waiting++;
      LOCK.notifyAll();
      while (!go) { try { LOCK.wait(); } catch (InterruptedException e) { return "interrupted"; } }
    }
    return "parked";
  }

  public static void main(String[] args) throws Exception {
    Thread[] t = new Thread[7];
    // Hot first: with go set, nothing waits.
    go = true;
    for (int i = 0; i < 60; i++) { rec(i % 30, new Base()); blocked(new Door(), i); }
    go = false; waiting = 0;
    for (int i = 0; i < t.length; i++) {
      int n = i;
      t[i] = new Thread(() -> { Object r = rec(25 + n * 3, n % 2 == 0 ? new Base() : new Locked()); synchronized (RESULTS) { RESULTS.put("thread " + n, r); } });
      t[i].start();
    }
    synchronized (LOCK) { while (waiting < t.length) LOCK.wait(); }
    Door door = new Door();
    Thread[] b = new Thread[6];
    synchronized (door) { synchronized (Door.class) {
      for (int i = 0; i < b.length; i++) {
        int n = i;
        b[i] = new Thread(() -> { Object r = blocked(door, n); synchronized (RESULTS) { RESULTS.put("thread blocked " + n, r); } });
        b[i].start();
      }
      for (Thread x : b) while (x.getState() != Thread.State.BLOCKED) Thread.sleep(5);
      if (args.length > 0) { System.loadLibrary("snap"); int r = Snap.take(); System.out.println("Snap.take() = " + r); }
      System.gc();
    } }
    for (Thread x : b) x.join();
    synchronized (LOCK) { go = true; LOCK.notifyAll(); }
    for (Thread x : t) x.join();
    for (Map.Entry<String, Object> e : RESULTS.entrySet()) System.out.println(e.getKey() + " " + e.getValue().toString().hashCode() + " " + e.getValue());
    long sum = 0;
    for (int i = 0; i < 60; i++) sum = sum * 31 + rec(i % 30, new Locked()).toString().hashCode();
    System.out.println("after " + sum);
  }
}
