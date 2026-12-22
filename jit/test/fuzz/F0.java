import java.lang.classfile.ClassFile;
import java.lang.constant.*;
import java.lang.invoke.*;
import java.util.*;
import java.util.concurrent.atomic.*;
import java.util.function.*;

/**
 * What a random program seldom does right, written by hand and run beside the generated ones: stack
 * overflows, contended locks, wait and notify, memory ordering, unbalanced monitors, loops entered once,
 * class initialisation, and tables of edge values. "HotSpot's answers" here are often a fixed truth.
 */
public final class F0 extends Rt.Prog {
  static final class S extends Rt.SB { void fold(Rt.H h) {} }
  Rt.SB fresh(int k) { return new S(); }
  boolean threads() { return false; }
  void reset() {}
  void statics(Rt.H h) {}
  void shared(Rt.H h) {}
  // What the engine is known not to do is left out, but for FUZZ_STRICT=1: a call-less loop in Zero's interpreter
  // never polls, so a collection waits for its end ("spinning"); compiled code returns with a monitor still held
  // where the interpreter throws IllegalMonitorStateException (RAW's first three).
  private static final String[] CASES = {"overflow", "overflowLocked", "contended", "contendedMethods", "waitNotify", "handOver", "dekker", "publish", "treiber", "casCount", "hashUnderLock", "recursion", "unbalanced",
    "copies", "copyTypes", "ints", "longs", "doubles", "floats", "sizes", "init", "initThrows", "loopInts", "loopRefs", "loopLocked", "loopThrows", "loopNested", "loopSwitch", "loopWide", "loopThreads", "monitors", "interfaces", "deep", "throwLocked", "spinning"};
  String[] cases() { return Rt.STRICT ? CASES : Arrays.copyOf(CASES, CASES.length - 1); }
  int rounds(int m) { return switch (CASES[m]) { case "hashUnderLock", "recursion", "monitors", "interfaces", "throwLocked" -> 0; case "deep" -> 6; case "initThrows", "init" -> 3; case "copies", "copyTypes", "ints", "longs", "doubles", "floats" -> 3; case "unbalanced" -> 30; default -> 2; }; }
  Object call(int m, Rt.SB s, int i) {
    try {
      return switch (CASES[m]) {
        case "overflow" -> overflow(i); case "overflowLocked" -> overflowLocked(i); case "contended" -> contended(); case "contendedMethods" -> contendedMethods(); case "waitNotify" -> waitNotify(); case "handOver" -> handOver(); case "dekker" -> dekker(); case "publish" -> publish(); case "treiber" -> treiber(); case "casCount" -> casCount();
        case "hashUnderLock" -> hashUnderLock(i); case "recursion" -> recursion(i); case "unbalanced" -> unbalanced(i); case "copies" -> copies(s); case "copyTypes" -> copyTypes(s); case "ints" -> ints(s); case "longs" -> longs(s); case "doubles" -> doubles(s); case "floats" -> floats(s); case "sizes" -> sizes(s);
        case "init" -> init(i); case "initThrows" -> initThrows(s); case "loopInts" -> loopInts(i); case "loopRefs" -> loopRefs(i); case "loopLocked" -> loopLocked(s, i); case "loopThrows" -> loopThrows(s, i); case "loopNested" -> loopNested(i); case "loopSwitch" -> loopSwitch(i); case "loopWide" -> loopWide(i, i, i, i, i); case "loopThreads" -> loopThreads();
        case "spinning" -> spinning(); case "deep" -> deep(i); case "throwLocked" -> throwLocked(s, i); case "monitors" -> monitors(s, i); case "interfaces" -> interfaces(s, i); default -> throw new AssertionError();
      };
    } catch (InterruptedException e) { throw new Error(e); }
  }

  /** Every body on a thread of its own, all let go at once. */
  static void together(Runnable... r) throws InterruptedException {
    Thread[] t = new Thread[r.length]; AtomicInteger ready = new AtomicInteger(); Throwable[] bad = new Throwable[1];
    for (int i = 0; i < r.length; i++) {
      Runnable x = r[i];
      (t[i] = new Thread(() -> { ready.incrementAndGet(); while (ready.get() < r.length) Thread.onSpinWait(); try { x.run(); } catch (Throwable e) { bad[0] = e; } })).start();
    }
    for (Thread x : t) x.join();
    if (bad[0] != null) throw new Error("in a thread", bad[0]);
  }

  // ---- the stack

  interface Down { long down(long d); }
  static int deepest;
  static long down(long d) { deepest = (int) d; return 1 + down(d + 1); }
  static synchronized long downLocked(long d) { deepest = (int) d; return 1 + downLocked(d + 1); }
  long downVirtual(int a, long d, double e) { deepest = (int) d; return 1 + downVirtual(a, d + 1, e * 2); }
  synchronized long downVirtualLocked(long d) { deepest = (int) d; return 1 + downVirtualLocked(d + 1); }
  static long downBlock(Object o, long d) { synchronized (o) { deepest = (int) d; return 1 + downBlock(o, d + 1); } }
  static long downFinally(long d, int[] in) { in[0]++; try { return d > 1 << 20 ? 0 : 1 + downFinally(d + 1, in); } finally { in[1]++; } }
  static String over(LongSupplier f) {
    deepest = 0;
    try { f.getAsLong(); return "no overflow"; } catch (StackOverflowError e) { return deepest > 200 ? "overflow" : "overflow at " + deepest; }
  }
  String overflow(int i) {
    Down[] d = new Down[1]; d[0] = x -> { deepest = (int) x; return 1 + d[0].down(x + 1); };
    String s = over(() -> down(0)) + over(() -> downVirtual(1, 0, 1)) + over(() -> d[0].down(0));
    for (int k = 0; k < 60; k++) s = s.length() > 300 ? s : s + over(() -> k30(30));  // no overflow: it goes on working
    return s + over(() -> down(0));
  }
  static long k30(int n) { return n == 0 ? 0 : 1 + k30(n - 1); }
  String overflowLocked(int i) throws InterruptedException {
    Object o = new Object();
    String s = over(() -> downLocked(0)) + Thread.holdsLock(F0.class) + over(() -> downVirtualLocked(0)) + Thread.holdsLock(this) + over(() -> downBlock(o, 0)) + Thread.holdsLock(o);
    boolean[] got = new boolean[3];  // and another thread can have them
    Thread t = new Thread(() -> { synchronized (F0.class) { got[0] = true; } synchronized (this) { got[1] = true; } synchronized (o) { got[2] = true; } }); t.start(); t.join();
    return s + Arrays.toString(got);
  }

  // ---- locks and threads

  static int plain; int field; static final int MANY = 3000;
  String contended() throws InterruptedException {
    plain = 0; Object lk = new Object(); int[] sum = {0};
    Runnable r = () -> { for (int i = 0; i < MANY; i++) { synchronized (lk) { int x = plain; if ((i & 7) == 0) synchronized (lk) { sum[0]++; } plain = x + 1; } } };
    Runnable q = () -> { for (int i = 0; i < MANY; i++) { try { synchronized (lk) { int x = plain; plain = x + 1; if (i % 50 == 0) throw new IllegalStateException(); } } catch (IllegalStateException e) { if (Thread.holdsLock(lk)) plain += 1000; } } };
    together(r, q, r); return plain + " " + sum[0];
  }
  static synchronized void incStatic() { int x = plain; plain = x + 1; }
  synchronized int inc(int by) { int x = field; if (by > 1) inc(by - 1); field = x + 1; return x; }
  synchronized void incThrow(int i) { int x = field; field = x + 1; if ((i & 15) == 0) throw new RuntimeException("t"); }
  String contendedMethods() throws InterruptedException {
    plain = 0; field = 0;
    together(() -> { for (int i = 0; i < MANY; i++) { incStatic(); inc(1); } }, () -> { for (int i = 0; i < MANY; i++) { inc(3); incStatic(); } }, () -> { for (int i = 0; i < MANY; i++) { try { incThrow(i); } catch (RuntimeException e) { incStatic(); } } });
    return plain + " " + field;
  }
  static int turn;
  String waitNotify() throws InterruptedException {
    Object lk = new Object(); turn = 0; int n = 200; int[] seen = new int[3]; boolean[] bad = new boolean[1];
    Runnable[] r = new Runnable[3];
    for (int k = 0; k < 3; k++) {
      int me = k;
      r[k] = () -> { for (int i = 0; i < n; i++) synchronized (lk) { synchronized (lk) { synchronized (lk) {
        while (turn % 3 != me) try { lk.wait(); } catch (InterruptedException e) { bad[0] = true; }
        seen[me]++; turn++; lk.notifyAll(); } if (!Thread.holdsLock(lk)) bad[0] = true; } } };
    }
    together(r); return turn + Arrays.toString(seen) + bad[0] + Thread.holdsLock(lk);
  }
  /** One slot between a producer and a consumer; notify, not notifyAll; the lock an object with a hash. */
  String handOver() throws InterruptedException {
    Object lk = new Object(); int h = System.identityHashCode(lk); int[] slot = {-1}; long[] sum = {0};
    together(() -> { for (int i = 0; i < 400; i++) synchronized (lk) { while (slot[0] >= 0) try { lk.wait(); } catch (InterruptedException e) {} slot[0] = i; lk.notify(); } },
      () -> { for (int i = 0; i < 400; i++) synchronized (lk) { while (slot[0] < 0) try { lk.wait(5); } catch (InterruptedException e) {} sum[0] = sum[0] * 31 + slot[0]; slot[0] = -1; lk.notify(); } });
    return sum[0] + " " + (h == lk.hashCode());
  }
  static volatile int vx, vy, rx, ry; static int px; static volatile int round;
  /** x = 1; read y | y = 1; read x: with volatiles, never both 0. */
  String dekker() throws InterruptedException {
    int n = 1500, bad = 0; AtomicInteger at = new AtomicInteger(); int[] both = {0};
    Consumer<Integer> meet = k -> { at.incrementAndGet(); for (int spin = 0; at.get() < k; ) if (++spin > 200) { Thread.yield(); spin = 0; } };
    together(() -> { for (int i = 0; i < n; i++) { meet.accept(4 * i + 2); vx = 1; rx = vy; meet.accept(4 * i + 4); if (rx == 0 && ry == 0) both[0]++; vx = 0; vy = 0; at.get(); round = i; } },
      () -> { for (int i = 0; i < n; i++) { meet.accept(4 * i + 2); vy = 1; ry = vx; meet.accept(4 * i + 4); while (round != i) Thread.onSpinWait(); } });
    round = -1; return "both 0: " + both[0];
  }
  static final VarHandle PX; static final class Box { int a; long b; Object c; Box(int i) { a = i; b = i * 3L; c = "c" + i; } }
  static Box box;
  static { try { PX = MethodHandles.lookup().findStaticVarHandle(F0.class, "box", Box.class); } catch (ReflectiveOperationException e) { throw new Error(e); } }
  String publish() throws InterruptedException {
    box = null; int n = 4000; boolean[] bad = new boolean[1]; int[] last = {0};
    together(() -> { for (int i = 1; i <= n; i++) PX.setRelease(new Box(i)); },
      () -> { int seen = 0; while (seen < n) { Box b = (Box) PX.getAcquire(); if (b == null) continue; if (b.a < seen || b.b != b.a * 3L || !b.c.equals("c" + b.a)) bad[0] = true; seen = b.a; } last[0] = seen; });
    return last[0] + " " + bad[0];
  }
  static final class Link { final int v; Link next; Link(int v) { this.v = v; } }
  String treiber() throws InterruptedException {
    AtomicReference<Link> top = new AtomicReference<>(); AtomicLong popped = new AtomicLong(); int n = 1500;
    Runnable r = () -> { for (int i = 1; i <= n; i++) { Link l = new Link(i); do l.next = top.get(); while (!top.compareAndSet(l.next, l)); if ((i & 1) == 0) { Link p; do p = top.get(); while (p != null && !top.compareAndSet(p, p.next)); if (p != null) popped.addAndGet(p.v); } } };
    together(r, r, r); long left = 0; for (Link l = top.get(); l != null; l = l.next) left += l.v; return "" + (left + popped.get());
  }
  String casCount() throws InterruptedException {
    AtomicInteger a = new AtomicInteger(); AtomicLong b = new AtomicLong(); AtomicIntegerArray c = new AtomicIntegerArray(4); LongAdder d = new LongAdder(); int n = 3000;
    Runnable r = () -> { for (int i = 0; i < n; i++) { a.incrementAndGet(); b.getAndAdd(i); c.addAndGet(i & 3, 2); d.increment(); int o; do o = a.get(); while (!a.compareAndSet(o, o + 2)); a.updateAndGet(q -> q + 1); } };
    together(r, r, r); return a + " " + b + " " + c + " " + d;
  }
  String hashUnderLock(int i) {
    Object a = new Object(), b = new int[i & 7], c = new A1(); StringBuilder s = new StringBuilder(); int hb = b.hashCode();
    synchronized (a) { int h = a.hashCode(); synchronized (a) { s.append(h == System.identityHashCode(a)); } if (i % 40 == 0) System.gc(); s.append(h == a.hashCode()).append(Thread.holdsLock(a)); }
    synchronized (b) { s.append(hb == b.hashCode()); if (i % 40 == 1) System.gc(); synchronized (b) { s.append(hb == System.identityHashCode(b)); } }
    s.append(hb == b.hashCode()).append(Thread.holdsLock(a)).append(Thread.holdsLock(b)).append(c.hashCode()).append(System.identityHashCode(c) == System.identityHashCode(c)).append(System.identityHashCode(null));
    try { a.notify(); } catch (IllegalMonitorStateException e) { s.append(e.getMessage()); }
    return s.toString();
  }
  static class A1 { public int hashCode() { return 5; } }
  /** A lock taken n deep and let go by returns, breaks and exceptions. */
  static int nest(Object o, int n) {
    if (n == 0) return 0;
    synchronized (o) {
      if (n % 5 == 0) try { synchronized (o) { throw new IllegalArgumentException("n" + n); } } catch (IllegalArgumentException e) { if (!Thread.holdsLock(o)) return -1000; }
      for (int k = 0; ; k++) synchronized (o) { if (k == 2) break; }
      return 1 + nest(o, n - 1);
    }
  }
  String recursion(int i) { Object o = new Object(); String s = nest(o, i % 40) + " " + Thread.holdsLock(o); try { synchronized (o) { nest(null, 1); } } catch (NullPointerException e) { s += e.getMessage() + Thread.holdsLock(o); } return s; }

  // Monitors that javac never writes. HotSpot runs such methods in the interpreter only.
  interface Raw { void run(Object a, Object b); }
  static MethodHandle[] raw;
  static final String[] RAW = Rt.STRICT ? new String[]{"enterOnly", "twiceOnce", "throwHeld", "exitOnly", "onceTwice", "crossed"} : new String[]{"exitOnly", "onceTwice", "crossed"};
  static byte[] rawClass() {
    ClassDesc O = ConstantDescs.CD_Object; MethodTypeDesc t = MethodTypeDesc.of(ConstantDescs.CD_int, O, O);
    return ClassFile.of().build(ClassDesc.of("F0Raw"), c -> { for (String n : RAW) c.withMethodBody(n, t, ClassFile.ACC_STATIC | ClassFile.ACC_PUBLIC, b -> {
      switch (n) {
        case "exitOnly" -> b.aload(0).monitorexit(); case "enterOnly" -> b.aload(0).monitorenter(); case "twiceOnce" -> b.aload(0).monitorenter().aload(0).monitorenter().aload(0).monitorexit(); case "onceTwice" -> b.aload(0).monitorenter().aload(0).monitorexit().aload(0).monitorexit();
        case "crossed" -> b.aload(0).monitorenter().aload(1).monitorenter().aload(0).monitorexit().aload(1).monitorexit(); default -> b.aload(0).monitorenter().aconst_null().athrow();
      }
      if (!n.equals("throwHeld")) b.iconst_1().ireturn(); }); });
  }
  String unbalanced(int i) {
    try {
      if (raw == null) {
        MethodHandles.Lookup l = MethodHandles.lookup().defineHiddenClass(rawClass(), true); MethodHandle[] m = new MethodHandle[RAW.length];
        for (int k = 0; k < m.length; k++) m[k] = l.findStatic(l.lookupClass(), RAW[k], MethodType.methodType(int.class, Object.class, Object.class)); raw = m;
      }
    } catch (ReflectiveOperationException e) { throw new Error(e); }
    StringBuilder s = new StringBuilder();
    for (int k = 0; k < RAW.length; k++) {
      Object a = new Object(), b = new Object(); s.append(' ').append(RAW[k]).append(' ');
      try { s.append((int) raw[k].invokeExact(a, b)); } catch (Throwable e) { s.append(e.getClass().getSimpleName()); }
      s.append(Thread.holdsLock(a)).append(Thread.holdsLock(b));
    }
    return s.toString();
  }

  // ---- tables

  static final int[] P = {-1, 0, 1, 3, 7, 8, 9, Integer.MAX_VALUE};
  static void copy(Rt.SB s, Object a, int x, Object b, int y, int n) { try { System.arraycopy(a, x, b, y, n); s.t(1); } catch (RuntimeException e) { s.t(e.getClass().getName()); s.t(Rt.STRICT ? e.getMessage() : Rt.H.known(e, e.getMessage())); } }
  static String copies(Rt.SB s) {
    for (int x : P) for (int y : P) for (int n : P) {
      byte[] a = {1, 2, 3, 4, 5, 6, 7, 8}; copy(s, a, x, a, y, n); s.t(a); int[] b = {1, 2, 3, 4, 5, 6, 7, 8}; copy(s, b, x, b, y, n); s.t(b); Object[] c = {"1", "2", "3", null, "5", "6", "7", "8"}; copy(s, c, x, c, y, n); s.t(c);
    }
    for (int len = 0; len < 70; len += 3) for (int off = 0; off < 5; off++) {  // short and long, both ways over themselves
      byte[] a = new byte[80]; char[] c = new char[80]; long[] l = new long[80]; for (int i = 0; i < 80; i++) { a[i] = (byte) i; c[i] = (char) i; l[i] = i; }
      System.arraycopy(a, off, a, 5, len); System.arraycopy(a, 5, a, off, len); System.arraycopy(c, off, c, 5, len); System.arraycopy(c, 5, c, off, len); System.arraycopy(l, off, l, 5, len); System.arraycopy(l, 5, l, off, len); s.t(a); s.t(c); s.t(l);
    }
    return "done";
  }
  static String copyTypes(Rt.SB s) {
    Object[] all = {new int[8], new long[8], new byte[8], new boolean[8], new char[8], new short[8], new float[8], new double[8], new Object[]{"a", 1, null, "b", 2L, "c", 'c', "d"}, new String[]{"p", "q", null, "r", "s", "t", "u", "v"}, new Integer[]{1, 2, 3, 4, 5, 6, 7, 8}, new CharSequence[8], new int[8][1], new Object[8][1], "no array", null, new Number[]{1, 2f, 3, 4, 5, 6, 7, 8}};
    for (Object a : all) for (Object b : all) for (int n : new int[]{0, 1, 5, 9}) {
      Object to = b instanceof Object[] o ? o.clone() : b instanceof int[] k ? k.clone() : b; copy(s, a, 0, to, 1, n); if (!(to instanceof int[][] || to instanceof Object[][])) s.t(to);
    }
    return "done";
  }
  static final int[] I = {0, 1, -1, 2, 7, 31, 32, 33, 63, 64, 100, -100, 255, 0x7fff, 0x8000, 0xffff, 0x12345678, Integer.MAX_VALUE, Integer.MIN_VALUE, Integer.MIN_VALUE + 1};
  static final long[] J = {0, 1, -1, 2, 31, 32, 63, 64, 65, 0x7fffffffL, 0x80000000L, 0xffffffffL, 0x100000000L, 0x123456789abcdefL, Long.MAX_VALUE, Long.MIN_VALUE, Long.MIN_VALUE + 1};
  static final double[] D = {0d, -0d, 1, -1, .5, -.5, 1.5, 2.5, -2.5, .49999999999999994, 1e-310, Double.MIN_VALUE, Double.MIN_NORMAL, 3.7, 1e9, 2147483647.5, -2147483649d, 1e19, -1e19, 4503599627370497.5, 9007199254740993d, Double.MAX_VALUE, Double.POSITIVE_INFINITY, Double.NEGATIVE_INFINITY, Double.NaN, Math.PI, 709.9, -745.2};
  static final float[] G = {0f, -0f, 1, -1, .5f, 1.5f, 2.5f, -2.5f, .49999997f, 1e-42f, Float.MIN_VALUE, 2.1474836e9f, -2.1474836e9f, 9.3e18f, 8388609f, Float.MAX_VALUE, Float.POSITIVE_INFINITY, Float.NEGATIVE_INFINITY, Float.NaN, 65504f, 65520f};
  static void t2(Rt.SB s, IntBinaryOperator f, int a, int b) { try { s.t(f.applyAsInt(a, b)); } catch (ArithmeticException e) { s.t(Rt.STRICT ? e.getMessage() : Rt.H.known(e, e.getMessage())); } }
  static String ints(Rt.SB s) {
    for (int a : I) {
      s.t(Integer.bitCount(a)); s.t(Integer.numberOfLeadingZeros(a)); s.t(Integer.numberOfTrailingZeros(a)); s.t(Integer.reverse(a)); s.t(Integer.reverseBytes(a)); s.t(Integer.highestOneBit(a)); s.t(Integer.lowestOneBit(a)); s.t(Math.abs(a)); s.t(-a); s.t((byte) a); s.t((short) a); s.t((char) a); s.t((long) a); s.t(Short.reverseBytes((short) a)); s.t(Character.reverseBytes((char) a));
      s.h.v((double) (float) a); s.h.v((double) a); s.t(Float.floatToRawIntBits(Float.intBitsToFloat(a & 0xff7fffff)));
      t2(s, (x, y) -> Math.negateExact(x), a, 0); t2(s, (x, y) -> Math.incrementExact(x), a, 0); t2(s, (x, y) -> Math.decrementExact(x), a, 0); t2(s, (x, y) -> Math.absExact(x), a, 0);
      for (int b : I) {
        s.t(a + b); s.t(a - b); s.t(a * b); s.t(a << b); s.t(a >> b); s.t(a >>> b); t2(s, (x, y) -> x / y, a, b); t2(s, (x, y) -> x % y, a, b); s.t(Integer.rotateLeft(a, b)); s.t(Integer.rotateRight(a, b)); s.t(Math.min(a, b)); s.t(Math.max(a, b)); s.t(Integer.compareUnsigned(a, b)); s.t(Integer.compare(a, b)); s.t(Math.multiplyFull(a, b));
        t2(s, Math::addExact, a, b); t2(s, Math::subtractExact, a, b); t2(s, Math::multiplyExact, a, b); t2(s, Math::floorDiv, a, b); t2(s, Math::floorMod, a, b); t2(s, Math::ceilDiv, a, b); t2(s, Integer::divideUnsigned, a, b); t2(s, Integer::remainderUnsigned, a, b);
      }
    }
    return "done";
  }
  static void t3(Rt.SB s, LongBinaryOperator f, long a, long b) { try { s.t(f.applyAsLong(a, b)); } catch (ArithmeticException e) { s.t(Rt.STRICT ? e.getMessage() : Rt.H.known(e, e.getMessage())); } }
  static String longs(Rt.SB s) {
    for (long a : J) {
      s.t(Long.bitCount(a)); s.t(Long.numberOfLeadingZeros(a)); s.t(Long.numberOfTrailingZeros(a)); s.t(Long.reverse(a)); s.t(Long.reverseBytes(a)); s.t(Long.highestOneBit(a)); s.t(Long.lowestOneBit(a)); s.t(Math.abs(a)); s.t((int) a); s.h.v((double) a); s.h.v((double) (float) a); s.t(Long.hashCode(a)); s.h.v(Double.longBitsToDouble(a));
      t3(s, (x, y) -> Math.toIntExact(x), a, 0L); t3(s, (x, y) -> Math.negateExact(x), a, 0L);
      for (long b : J) {
        s.t(a + b); s.t(a * b); s.t(a << b); s.t(a >> b); s.t(a >>> b); t3(s, (x, y) -> x / y, a, b); t3(s, (x, y) -> x % y, a, b); s.t(Long.rotateLeft(a, (int) b)); s.t(Math.min(a, b)); s.t(Math.max(a, b)); s.t(Long.compare(a, b)); s.t(Long.compareUnsigned(a, b)); s.t(Math.multiplyHigh(a, b)); s.t(Math.unsignedMultiplyHigh(a, b));
        t3(s, Math::addExact, a, b); t3(s, Math::subtractExact, a, b); t3(s, Math::multiplyExact, a, b); t3(s, Math::floorDiv, a, b); t3(s, Math::floorMod, a, b); t3(s, Long::divideUnsigned, a, b); t3(s, Long::remainderUnsigned, a, b);
      }
    }
    return "done";
  }
  static String doubles(Rt.SB s) {
    Rt.H h = s.h;
    for (double a : D) {
      h.v((long) a); h.v((int) a); h.v((double) (float) a); h.v(Math.round(a)); h.v(Math.floor(a)); h.v(Math.ceil(a)); h.v(Math.rint(a)); h.v(Math.abs(a)); h.v(Math.sqrt(a)); h.v(Math.signum(a)); h.v(Math.getExponent(a)); h.v(Math.ulp(a)); h.v(Math.nextUp(a)); h.v(Math.nextDown(a)); h.v(Double.doubleToRawLongBits(a) == Double.doubleToLongBits(a) ? 1 : 0); h.v((byte) a); h.v((char) a);
      h.v(Math.sin(a)); h.v(Math.cos(a)); h.v(Math.tan(a)); h.v(Math.asin(a)); h.v(Math.acos(a)); h.v(Math.atan(a)); h.v(Math.exp(a)); h.v(Math.log(a)); h.v(Math.log10(a)); h.v(Math.cbrt(a)); h.v(Math.sinh(a)); h.v(Math.cosh(a)); h.v(Math.tanh(a)); h.v(Math.expm1(a)); h.v(Math.log1p(a)); h.v(Math.toDegrees(a)); h.v(Double.toString(a)); h.v(Double.isNaN(a) || Double.isInfinite(a) ? 1 : 0);
      for (double b : D) { h.v(a + b); h.v(a - b); h.v(a * b); h.v(a / b); h.v(a % b); h.v(Math.min(a, b)); h.v(Math.max(a, b)); h.v(Math.pow(a, b)); h.v(Math.atan2(a, b)); h.v(Math.hypot(a, b)); h.v(Math.copySign(a, b)); h.v(Math.IEEEremainder(a, b)); h.v(Math.fma(a, b, 1.5)); h.v(Math.fma(a, .3, b)); h.v(Double.compare(a, b)); h.v((a < b ? 1 : 0) + (a <= b ? 2 : 0) + (a > b ? 4 : 0) + (a >= b ? 8 : 0) + (a == b ? 16 : 0) + (a != b ? 32 : 0)); }
      for (int b : I) h.v(Math.scalb(a, b));
    }
    return "done";
  }
  static String floats(Rt.SB s) {
    Rt.H h = s.h;
    for (float a : G) {
      h.v((long) a); h.v((int) a); h.v((double) a); h.v(Math.round(a)); h.v((double) Math.abs(a)); h.v((double) Math.signum(a)); h.v((double) Math.ulp(a)); h.v((double) Math.nextUp(a)); h.v(Float.floatToIntBits(a)); h.v(Float.floatToFloat16(a)); h.v(Math.getExponent(a)); h.v(Float.toString(a)); h.v((double) (float) Math.sqrt(a));
      for (float b : G) { h.v((double) (a + b)); h.v((double) (a - b)); h.v((double) (a * b)); h.v((double) (a / b)); h.v((double) (a % b)); h.v((double) Math.min(a, b)); h.v((double) Math.max(a, b)); h.v((double) Math.copySign(a, b)); h.v((double) Math.fma(a, b, 1.5f)); h.v((double) Math.fma(a, .3f, b)); h.v(Float.compare(a, b)); h.v((a < b ? 1 : 0) + (a <= b ? 2 : 0) + (a > b ? 4 : 0) + (a >= b ? 8 : 0) + (a == b ? 16 : 0)); }
    }
    return "done";
  }
  static Object array(int kind, int n) {
    return switch (kind) { case 0 -> new boolean[n]; case 1 -> new byte[n]; case 2 -> new char[n]; case 3 -> new short[n]; case 4 -> new int[n]; case 5 -> new long[n]; case 6 -> new float[n]; case 7 -> new double[n]; case 8 -> new Object[n]; case 9 -> new String[n]; case 10 -> new int[n][]; case 11 -> new int[2][n]; case 12 -> new Object[n][2]; default -> new A1[n]; };
  }
  /** Lengths about every limit: a thread's buffer, 32-bit sizes, less than none. The new array is all zero. */
  static String sizes(Rt.SB s) {
    int[] n = {0, 1, 2, 3, 5, 8, 13, 14, 15, 16, 17, 30, 31, 32, 33, 100, 127, 128, 129, 255, 1000, 1023, 1024, 5000, 70000, 300000, -1, -7, Integer.MIN_VALUE, Integer.MAX_VALUE};
    for (int k = 0; k < 14; k++) for (int len : n) {
      if (len > 5000 && len < 1 << 30 && k > 10) continue;
      if (len == Integer.MAX_VALUE && k == 11) continue;
      for (int again = 0; again < (len >= 0 && len < 200 ? 6 : 1); again++) try {
        Object a = array(k, len); int got = java.lang.reflect.Array.getLength(a); s.t(got); s.t(a.getClass());
        if (a instanceof byte[] b) { for (byte x : b) if (x != 0) s.t("not zero"); Arrays.fill(b, (byte) -1); } if (a instanceof int[] b) { for (int x : b) if (x != 0) s.t("not zero"); Arrays.fill(b, -1); } if (a instanceof long[] b) { for (long x : b) if (x != 0) s.t("not zero"); Arrays.fill(b, -1); } if (k >= 8 && k != 11) for (Object x : (Object[]) a) if (x != null && k != 12) s.t("not null");
      } catch (NegativeArraySizeException e) { s.t(e.getMessage()); } catch (OutOfMemoryError e) { s.t("out of memory"); }
    }
    return "done";
  }

  // ---- classes initialised under compiled code

  static int inits;
  static class Late { static int v = ++inits * 100; static int f(int i) { return v + i; } int z = v; }
  static class Late2 { static final int[] A = {++inits, 7}; }
  static class Late3 extends Late2 { static Object o = "o" + (++inits); static void none() {} }
  static String init(int i) {
    long x = 0; for (int k = 0; k < 3000; k++) { if (k > 1000) x += Late.f(k); if (k > 1500) x += new Late().z; if (k > 2000) x += Late3.A[1]; if (k == 2500) Late3.none(); if (k > 2600) x += Late3.o.hashCode(); }
    return x + " " + inits;
  }
  static class Fails { static int v = Integer.parseInt("no"); static void f() {} }
  static String initThrows(Rt.SB s) {
    for (int k = 0; k < 60; k++) for (int how = 0; how < 3; how++) try { if (how == 0) Fails.f(); else if (how == 1) Fails.v++; else new Fails(); s.t("no exception"); } catch (LinkageError e) { s.t(e.getClass().getName() + e.getMessage()); }
    return "done";
  }

  // ---- loops entered once (on-stack replacement): every kind of local alive, and what the frame holds besides

  static String loopInts(int i) {
    int a = i, b = 1; long c = 3; float d = 1; double e = 2; byte f = 1; char g = 'a'; boolean h = false; short k = 1;
    for (int n = 0; n < 60000; n++) { a = a * 31 + n; b ^= a >>> 3; c += (long) a * b; d = d * .5f + n; e = e / 3 + c; f += n; g = (char) (g + a); h ^= (n & 3) == 1; k = (short) (k * 3 + 1); }
    return a + " " + b + " " + c + " " + d + " " + e + " " + f + " " + (int) g + " " + h + " " + k;
  }
  static String loopRefs(int i) {
    Object keep = "kept" + i; int[] sum = {i}; Link l = null; StringBuilder s = new StringBuilder(); Object never = null; ArrayList<Integer> list = new ArrayList<>();
    for (int n = 0; n < 20000; n++) { if (n % 100 == 0) l = null; Link m = new Link(n); m.next = l; l = m; sum[0] += l.next == null ? 1 : l.next.v; if (n % 5000 == 77) { System.gc(); s.append(keep); } list.add(n); if (list.size() > 50) list.clear(); if (never != null) s.append("never"); }
    return s + " " + sum[0] + " " + l.v + " " + list;
  }
  String loopLocked(Rt.SB s, int i) {
    Object o = new Object(), p = new int[1]; long x = 0;
    synchronized (o) { synchronized (this) { synchronized (o) {
      for (int n = 0; n < 9000; n++) { x += n; if (n % 1000 == 999) s.t(Thread.holdsLock(o) && Thread.holdsLock(this) ? 1 : 0); synchronized (p) { x ^= 3; } }
    } s.t(Thread.holdsLock(o) ? 1 : 0); } }
    return x + " " + Thread.holdsLock(o) + Thread.holdsLock(this) + Thread.holdsLock(p) + lockedLoop(i) + Thread.holdsLock(this);
  }
  synchronized long lockedLoop(int i) { long x = i; for (int n = 0; n < 9000; n++) { x = x * 7 + field; field = n; } if (!Thread.holdsLock(this)) x = -1; return x; }
  static String loopThrows(Rt.SB s, int i) {
    int[] a = new int[100]; String in = null; long x = 0; int caught = 0;
    try {
      for (int n = 0; ; n++) {
        try { a[n % 103] += n; x += a[n % 100]; if (n % 997 == 5) x += in.length(); if (n > 12000) throw new IllegalStateException("end " + n + " " + x); }
        catch (ArrayIndexOutOfBoundsException e) { caught++; if (n < 400) s.ex(e); } catch (NullPointerException e) { caught += 1000; s.ex(e); }
        finally { x++; }
      }
    } catch (IllegalStateException e) { s.ex(e); }
    return x + " " + caught;
  }
  static String loopNested(int i) {
    long x = i; int n = 0;
    outer: for (int a = 0; a < 40; a++) { Object o = "o" + a; for (int b = 0; b < 40; b++) { int c = 0; while (true) { if (++c > 12) break; x = x * 3 + a * b - c; n++; if (x % 1001 == 7) continue outer; } } x += o.hashCode(); }
    do { x ^= n; n--; } while (n > 0);
    return x + " " + n;
  }
  static String loopSwitch(int i) {
    int state = i & 1; long x = 1;
    for (int n = 0; n < 40000; n++) switch (state) { case 0: x += n; state = 3; break; case 1: x *= 3; state = 0; continue; case 3: x ^= x >>> 5; state = (int) (x & 1) == 0 ? 1 : 1000; break; case 1000: x -= 9; state = -5; break; default: state = 0; x = Long.rotateLeft(x, 3); }
    return x + " " + state;
  }
  static String loopWide(int a, long b, double c, float d, long e) {
    long x1 = a, x2 = b + 1, x3 = e + 2; double y1 = c, y2 = d; Object o = "o"; int z = 0;
    while (z < 30000) { long t = x1; x1 = x2 + z; x2 = x3 ^ t; x3 = t * 5; double u = y1; y1 = y2 + .5; y2 = u * .99; z++; if (z % 9999 == 0) o = o + "." + z; a += z; b -= a; }
    return x1 + " " + x2 + " " + x3 + " " + y1 + " " + y2 + " " + o + " " + a + " " + b;
  }
  static volatile boolean stop;
  static String spinning() throws InterruptedException {
    stop = false; Thread t = new Thread(() -> { while (!stop) {} }); t.start(); Thread.sleep(20); System.gc(); stop = true; t.join(); return "done";
  }
  /** A loop that only another thread ends; and three that run at once. */
  static String loopThreads() throws InterruptedException {
    stop = false; long[] n = new long[1], r = new long[2];
    Thread t = new Thread(() -> { long k = 0; while (!stop) k++; n[0] = k; }); t.start(); Thread.sleep(20); stop = true; t.join();
    together(() -> r[0] = loopInts(3).hashCode(), () -> r[1] = loopInts(3).hashCode(), () -> loopRefs(1));
    return "ended " + (r[0] == r[1]) + " " + r[0];
  }

  // ---- calls

  synchronized String monitors(Rt.SB s, int i) {
    Object[] o = {this, F0.class, s, "lit", new int[0], new A1()}; int held = 0;
    for (Object x : o) synchronized (x) { for (Object y : o) synchronized (y) { if (Thread.holdsLock(x) && Thread.holdsLock(y)) held++; } }
    for (Object x : o) if (x != this && Thread.holdsLock(x)) held += 100;
    try { synchronized (o[i % 6]) { synchronized ((Object) (i % 5 == 0 ? null : o[(i + 1) % 6])) { held += 7; } } } catch (NullPointerException e) { held--; }
    return held + " " + Thread.holdsLock(this);
  }
  interface P1 { default String p() { return "P1"; } String q(int i); static String st() { return "st"; } }
  interface P2 extends P1 { default String p() { return "P2" + P1.super.p(); } }
  record R1(int a) implements P1 { public String q(int i) { return "R1" + (a + i); } }
  record R2(int a) implements P2 { public synchronized String q(int i) { if (i % 11 == 0) throw new IllegalStateException("q" + i); return "R2" + (a - i); } }
  enum E implements P2 { X { public String q(int i) { return "X" + i; } }, Y { public String q(int i) { return p() + i; } public String p() { return "Y"; } } }
  static String interfaces(Rt.SB s, int i) {
    P1[] all = {new R1(i), new R2(i), E.X, E.Y, k -> "l" + k, null}; StringBuilder b = new StringBuilder(P1.st());
    for (P1 p : all) try { b.append(p.p()).append(p.q(i)); } catch (NullPointerException | IllegalStateException e) { s.ex(e); }
    Object o = i % 3 == 0 ? "no" : all[0]; try { b.append(((P1) o).p()); } catch (ClassCastException e) { b.append(e.getMessage()); }
    Comparable<Object> c = (Comparable) "a"; try { b.append(c.compareTo(i % 2 == 0 ? "b" : (Object) 1)); } catch (ClassCastException e) { b.append("cce"); }
    return b.toString();
  }

  /** Recursion that ends, well before any JVM's limit, by every kind of call; a collection at the bottom. */
  interface Walk { long walk(int n, Object o, long x); }
  static long walkStatic(int n, Object o, long x, double d) { if (n == 0) { System.gc(); return x + (long) d + o.hashCode() * 0; } Object mine = new int[] {n}; long r = walkStatic(n - 1, mine, x * 31 + n, d + .5); return r + ((int[]) mine)[0]; }
  long walkVirtual(int n, Object o, long x) { if (n == 0) return x; String mine = "w" + n; return walkVirtual(n - 1, mine, x ^ n) * 3 + mine.length(); }
  synchronized long walkLocked(int n, long x) { return n == 0 ? x : walkLocked(n - 1, x + n) + (Thread.holdsLock(this) ? 1 : 0); }
  static synchronized long walkLockedStatic(int n, Object o) { return n == 0 ? 1 : walkLockedStatic(n - 1, new Object[] {o}) + 1; }
  static long walkCatch(int n) { try { if (n == 0) throw new IllegalStateException("bottom"); return walkCatch(n - 1) + 1; } finally { if (n % 100 == 0) plain++; } }
  static final class Down1 implements Walk { Walk next; public long walk(int n, Object o, long x) { return n == 0 ? x : next.walk(n - 1, this, x + n) + 1; } }
  static final class Down2 implements Walk { Walk next; public synchronized long walk(int n, Object o, long x) { return n == 0 ? x : next.walk(n - 1, o, x * 3) - 1; } }
  String deep(int i) {
    int n = 300 + 100 * i; Down1 a = new Down1(); Down2 b = new Down2(); a.next = b; b.next = a; Walk[] l = new Walk[1]; l[0] = (k, o, x) -> k == 0 ? x : l[0].walk(k - 1, o, x + 5) * 7; plain = 0; String s;
    try { s = "" + walkCatch(n); } catch (IllegalStateException e) { s = e.getMessage() + e.getStackTrace().length + e.getStackTrace()[n].getMethodName(); }
    return s + plain + " " + walkStatic(n, "o", 1, .25) + " " + walkVirtual(n, "o", 1) + " " + walkLocked(n, 1) + " " + walkLockedStatic(n, null) + " " + a.walk(n, "o", 1) + " " + l[0].walk(n, "o", 1) + Thread.holdsLock(this) + Thread.holdsLock(b) + Thread.holdsLock(F0.class);
  }
  static synchronized int badStatic(int i) { if (i % 3 == 0) throw new IllegalArgumentException("s" + i); return new int[2][3].length + new int[3][i % 4].length + i; }
  synchronized int badVirtual(int i, Object o) { return ((String) o).length() + new int[4][i % 5 == 0 ? 1 : 0].length; }
  static final class Bad implements P1 { public synchronized String p() { throw new UnsupportedOperationException("p"); } public synchronized String q(int i) { return i % 2 == 0 ? "" + badStatic(i) : p(); } }
  /** Synchronized methods that throw, their own exception or one from under them: unlocked, and the right trace. */
  String throwLocked(Rt.SB s, int i) {
    P1 b = new Bad(); int n = 0;
    try { n += badStatic(i); } catch (RuntimeException e) { s.ex(e); }
    try { n += badVirtual(i, i % 4 == 0 ? (Object) i : i % 4 == 1 ? null : "abc"); } catch (RuntimeException e) { s.ex(e); }
    try { b.q(i); } catch (RuntimeException e) { s.ex(e); }
    synchronized (b) { try { b.q(i); } catch (RuntimeException e) { n += Thread.holdsLock(b) ? 1 : 1000; } }
    try { ((F0) (i % 7 == 0 ? null : this)).badVirtual(i, "x"); } catch (RuntimeException e) { s.ex(e); }
    return n + " " + Thread.holdsLock(this) + Thread.holdsLock(b) + Thread.holdsLock(F0.class);
  }
}
