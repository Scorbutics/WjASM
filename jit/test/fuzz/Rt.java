import java.util.*;
import java.util.concurrent.locks.LockSupport;
import java.util.function.*;

/**
 * What the generated programs (FuzzGen) run on, on both JVMs: the rounds, the answers folded into one hash
 * a method, exceptions thrown at chosen points, collections, and the threads (jit/test/fuzz.sh).
 *   java Rt run|threads|snap Class...
 *   -Dfuzz.strict=true         no difference forgiven (H.known)
 *   -Dfuzz.only=Class.method   only that one;  -Dfuzz.verbose=Class.method   its rounds in full
 */
public class Rt {
  static final int ROUNDS = Integer.getInteger("fuzz.rounds", 90), LONG_ROUNDS = 3, THREADS = 3;
  static final boolean STRICT = Boolean.getBoolean("fuzz.strict");
  static final String ONLY = System.getProperty("fuzz.only"), VERBOSE = System.getProperty("fuzz.verbose");

  /** An object that folds its own state, `depth` references deep. */
  public interface Desc { void d(H h, int depth); }

  /** The answers so far: a hash, and the text of them when they are wanted in full. */
  public static final class H {
    long h = 7; StringBuilder text;
    public void v(long x) { h = h * 1000003 + x; if (text != null) text.append(' ').append(x); }
    public void v(double x) { h = h * 1000003 + Double.doubleToLongBits(x); if (text != null) text.append(' ').append(x); }
    public void v(String s) { h = h * 1000003 + (s == null ? 0 : s.hashCode()); if (text != null) text.append(' ').append(s); }
    public void o(Object o, int depth) {
      if (o == null) { v("null"); return; }
      if (o instanceof Desc d) { v(o.getClass().getName()); if (depth > 0) d.d(this, depth - 1); return; }
      if (o instanceof String s) { v(s); return; }
      if (o instanceof Double || o instanceof Float) { v(((Number) o).doubleValue()); return; }
      if (o instanceof Number n) { v(n.longValue()); return; }
      if (o instanceof Boolean b) { v(b ? 1 : 0); return; }
      if (o instanceof Character c) { v(c); return; }
      if (o instanceof Class<?> c) { v(c.getName()); return; }
      if (o instanceof Throwable t) { ex(t); return; }
      if (o.getClass().isArray()) {
        v(o.getClass().getName());
        if (o instanceof int[] a) { v(a.length); for (int x : a) v(x); }
        else if (o instanceof long[] a) { v(a.length); for (long x : a) v(x); }
        else if (o instanceof byte[] a) { v(a.length); for (byte x : a) v(x); }
        else if (o instanceof char[] a) { v(a.length); for (char x : a) v(x); }
        else if (o instanceof short[] a) { v(a.length); for (short x : a) v(x); }
        else if (o instanceof boolean[] a) { v(a.length); for (boolean x : a) v(x ? 1 : 0); }
        else if (o instanceof float[] a) { v(a.length); for (float x : a) v(x); }
        else if (o instanceof double[] a) { v(a.length); for (double x : a) v(x); }
        else if (o instanceof Object[] a) { v(a.length); if (depth > 0) for (Object x : a) o(x, depth - 1); }
        return;
      }
      v("other");
    }
    /** The messages that Zero's interpreter (or the site's JDK) words otherwise, JIT or not (fuzz.strict: compared too). */
    static String known(Throwable t, String m) {
      if (t instanceof ArithmeticException && "/ by long zero".equals(m)) return "/ by zero";
      if (t instanceof ArrayStoreException && m != null && !m.startsWith("arraycopy")) return "";
      // Zero's interpreter throws for `aload_0; getfield`, once rewritten to one bytecode, at the aload_0: no message.
      if (t instanceof NullPointerException && (m == null || m.matches("Cannot read field \"\\w+\" because \"p\" is null"))) return "";
      // The site's JDK has no names of local variables, HotSpot's has.
      if (t instanceof NullPointerException && m != null && t.getStackTrace().length > 0 && !t.getStackTrace()[0].getClassName().matches("F.*|Rt.*")) return "in the JDK";
      return m;
    }
    /** Class, message and frames down to Rt.round; the lines of generated frames only (the JDK's are its own). */
    public void ex(Throwable t) {
      v(t.getClass().getName());
      if (t instanceof VirtualMachineError) return;  // where memory or the stack runs out is each JVM's own
      v(STRICT ? t.getMessage() : known(t, t.getMessage()));
      for (StackTraceElement e : t.getStackTrace()) {
        String c = e.getClassName();
        if (c.equals("Rt") && e.getMethodName().equals("round")) break;
        v(c); v(e.getMethodName());
        if (c.startsWith("F") || c.startsWith("Rt")) v(e.getLineNumber());
      }
      for (Throwable x : t.getSuppressed()) ex(x);
      if (t.getCause() != null) ex(t.getCause());
    }
  }

  public static class Checked extends Exception { Checked(String m) { super(m); } }
  public static class Bad extends Error { Bad(String m) { super(m); } }
  @SuppressWarnings("unchecked") static <T extends Throwable> void sneak(Throwable t) throws T { throw (T) t; }

  /** One thread's state: the generated class adds its fields. */
  public abstract static class SB {
    public H h = new H();
    public int fuel, fuse, salt; static int gcs;
    int parkIn = -1; Parking parking;
    boolean old;
    public Object gate = new Object();
    public final Thread me = Thread.currentThread();
    abstract void fold(H h);
    void held(H h) {}

    void rearm() { salt = salt * 1103515245 + 12345; fuse = 1 + ((salt >>> 16) & 31); }
    /** A point where a program may throw or be parked for a snapshot. */
    public void tick() {
      if (parkIn > 0 && --parkIn == 0) parking.park(this);
      if (--fuse != 0) return;
      rearm();
      switch ((salt >>> 21) & 7) {
        case 0: throw new IllegalStateException("tick " + salt);
        case 1: throw new Bad("tick " + salt);
        case 2: Rt.<RuntimeException>sneak(new Checked("tick " + salt)); break;
        case 3: throw new ArithmeticException();
        case 4: throw new RuntimeException("outer", new IllegalArgumentException("inner " + salt));
        case 5: Object o = null; o.hashCode(); break;
        case 6: Object s = "x"; Integer n = (Integer) s; break;
        default: throw new IndexOutOfBoundsException(salt);
      }
    }
    public <T> T nz(T t) { if (--fuse != 0) return t; rearm(); return null; }
    public int ix(int i) { if (--fuse != 0) return i; rearm(); return (salt >>> 20 & 1) == 0 ? -1 - (i & 15) : i + 100; }
    public int dz(int i) { if (--fuse != 0) return i | 1; rearm(); return 0; }
    boolean parked;
    /** Where a snapshot finds a thread with locks held (FuzzGen.leaves); most then leave by an exception. */
    public int stop(int i) {
      if (parkIn > 0) { parkIn = 0; parked = true; if (gate == GATE) synchronized (gate) { h.v(1); } else { parking.park(this); h.v(1); } }
      if (i % 3 != 1) { if ((i & 4) == 0) throw new IllegalStateException("stop" + i); throw new ArithmeticException("stop" + i); }
      return i;
    }
    public void t(long x) { h.v(x); }
    public void t(Object x) { h.o(x, 1); }
    public void ex(Throwable t) { h.ex(t); }
    /** A full collection now and then, else what makes a young one likely. */
    public void gc() { if (++gcs % 40 == 0) System.gc(); else churn(6000); }
    public void churn(int bytes) { for (int i = 0; i < bytes; i += 512) sink = new long[60]; }
    long[] sink;
  }

  /** Whether another thread gets the lock. */
  public static int free(Object lock) {
    Thread t = new Thread(() -> { synchronized (lock) { lock.notifyAll(); } }); t.setDaemon(true); t.start();
    try { t.join(FREE); } catch (InterruptedException e) {}
    return t.isAlive() ? 0 : 1;
  }
  static final int FREE = 20000;
  static int same(Object o) { return System.identityHashCode(o) == System.identityHashCode(o) ? 1 : 0; }
  static String cut(String s) { return s.length() > 40 ? s.substring(s.length() - 20) : s; }
  static int ap(IntUnaryOperator f, int x) { return f.applyAsInt(x); }
  static int ap2(IntUnaryOperator f, int x) { return f.applyAsInt(x) + f.applyAsInt(x + 1); }
  static int get(IntSupplier f) { return f.getAsInt(); }
  static void run(Runnable f) { f.run(); }
  /** For try-with-resources: what it closes, in order. */
  public static final class Res implements AutoCloseable {
    final SB s; final int k;
    Res(SB s, int k) { this.s = s; this.k = k; }
    public void close() { s.t(k); s.tick(); }
  }

  public abstract static class Prog {
    abstract SB fresh(int seed);
    abstract String[] cases();
    abstract boolean threads();
    abstract int rounds(int m);      // 0: the usual number
    abstract Object call(int m, SB s, int i);
    abstract void statics(H h);
    abstract void shared(H h);
    abstract void reset();
  }

  static void round(Prog p, int m, SB s, int i, boolean statics) {
    // Quiet rounds, then every kind of trouble, so that compiled code meets what it was not compiled with.
    s.fuel = 60; s.salt = i * 7919 + m; s.rearm();
    if (i % 3 != 2 || i < 30) s.fuse = 0;  // counts down from 0: never
    s.h.v(i);
    try { s.h.o(p.call(m, s, i), 2); } catch (Throwable t) { s.h.ex(t); }
    if (s.old) young();  // what an old object was given in compiled code is all that keeps it
    s.fold(s.h); s.held(s.h);
    if (statics) p.statics(s.h);
    if (s.h.text != null) { System.out.println(p.getClass().getName() + "." + p.cases()[m] + " round " + i + ":" + s.h.text); s.h.text.setLength(0); }
  }

  /** Fills the nursery (-Xmn): one young collection at least. */
  static void young() { for (int i = 0; i < 48; i++) eden = new long[8000]; eden = null; }
  static long[] eden;

  static void line(String s) { System.out.println(s); System.out.flush(); }

  static void run(Prog p) {
    String c = p.getClass().getName(); String[] names = p.cases();
    for (int m = 0; m < names.length; m++) {
      String id = c + "." + names[m];
      if (ONLY != null && !ONLY.equals(id)) continue;
      p.reset();
      int n = p.rounds(m) > 0 ? p.rounds(m) : ROUNDS;
      H h = new H(); if (id.equals(VERBOSE)) h.text = new StringBuilder();
      SB s = null;
      for (int i = 0; i < n; i++) {
        if (i % 6 == 0) { s = p.fresh(i); s.h = h; if (i == 60) { System.gc(); s.old = true; } }
        round(p, m, s, i, true);
      }
      line(id + " " + n + " " + Long.toHexString(h.h));
    }
  }

  /** Every thread runs every method on a state of its own; what they share, they only add to. */
  static void threads(Prog p) throws Exception {
    p.reset();
    String c = p.getClass().getName(); int n = p.cases().length;
    Worker[] w = new Worker[THREADS];
    for (int k = 0; k < THREADS; k++) { w[k] = new Worker(p, k, null); w[k].start(); }
    for (int k = 0; k < THREADS; k++) { w[k].join(); line(c + ".thread" + k + " " + Long.toHexString(w[k].h.h)); }
    H h = new H(); p.shared(h); line(c + ".shared " + Long.toHexString(h.h));
  }

  static final class Worker extends Thread {
    final Prog p; final int k; final Parking parking; final H h = new H();
    Worker(Prog p, int k, Parking parking) { super("fuzz-" + k); this.p = p; this.k = k; this.parking = parking; setDaemon(true); }
    public void run() {
      int n = p.cases().length;
      if ((p.getClass().getName() + ".thread" + k).equals(VERBOSE)) h.text = new StringBuilder();
      String only = ONLY == null ? null : ONLY.substring(ONLY.indexOf('.') + 1);
      // Three times of four a thread of a snapshot stops where it holds locks, in a case of its own, which it runs first.
      List<Integer> leaves = new ArrayList<>(); for (int m = 0; m < n; m++) if (p.cases()[m].startsWith("l")) leaves.add(m);
      int stops = parking == null ? -1 : leaves.isEmpty() || parking.at % 4 == 0 ? ((parking.at - k) % n + n) % n : leaves.get((parking.at + k) % leaves.size());
      int from = leaves.contains(stops) ? stops : k;
      for (int j = 0; j < n; j++) {
        int m = (j + from) % n;  // in a different order each: they meet compiled and interpreted code
        if (only != null && !only.startsWith("thread") && !only.equals("shared") && !only.equals(p.cases()[m])) continue;
        int rounds = p.rounds(m) > 0 ? 1 : ROUNDS / 2;
        boolean parks = m == stops;
        SB s = null;
        for (int i = 0; i < rounds; i++) {
          if (i % 6 == 0) { s = p.fresh(i); s.h = h; }
          if (parks && i == Math.max(0, rounds - 6)) {  // compiled by now: this round stops somewhere in it
            s.parking = parking;
            if (k % 2 == 0) s.parkIn = 1 + parking.at % 5; else { s.gate = GATE; s.parkIn = 40; }
          }
          round(p, m, s, i, false);
        }
      }
    }
  }

  /** Where the threads of a snapshot stop: in wait, in park, or at a monitorenter of their own code. */
  static final class Parking {
    final int at; volatile boolean open;
    Parking(int at) { this.at = at; }
    void park(SB s) {
      if (open) return;
      if (at % 2 == 0) { while (!open) LockSupport.park(this); return; }
      synchronized (this) { while (!open) try { wait(); } catch (InterruptedException e) {} }
    }
  }

  /** Threads that never stop by themselves: a snapshot finds them anywhere in this. */
  static final class Runner extends Thread {
    static volatile boolean stop; final int k; long first, rounds; String bad = "steady"; final Object lk = new Object(); int count;
    Runner(int k) { this.k = k; setDaemon(true); if (k > 0) first = work(k); }
    long work(int k) {
      long x = k; double d = 1; Object[] keep = new Object[8]; count = 0;
      for (int n = 0; n < 3000; n++) {
        x = x * 31 + n; d = d * .75 + n; keep[n & 7] = new int[] {n, (int) x};
        synchronized (lk) { count++; if ((n & 63) == 0) synchronized (lk) { x += deep(n & 15, keep); } }
        if (keep[n * 3 & 7] instanceof int[] a) x ^= a[1] - a[0];
        try { if (n % 700 == 5) ((int[]) keep[n & 7])[2]++; } catch (ArrayIndexOutOfBoundsException e) { x += e.getMessage().length(); }
      }
      return x + count + (long) d;
    }
    static synchronized long deep(int n, Object[] keep) { return n == 0 ? keep.length : deep(n - 1, new Object[] {keep, n}) * 3 + n; }
    /** One loop, entered once, before the snapshot, and left after it: every local follows from the round. */
    static String once() {
      long i = 0, x = 3; int j = 1; double d = 1; float f = 0; boolean odd = false; int[] mine = {7}; String s = "s"; Object[] keep = new Object[4]; Object lk = new Object();
      while (!stop) {
        i++; x += 7; j = j * 31 + 1; j = (j - 1) * 0xbdef7bdf; d += .5; f = f == 1023 ? 0 : f + 1; odd = !odd; keep[(int) i & 3] = new long[] {i};
        synchronized (lk) { for (int n = 0; n < 5; n++) mine[0] += n; mine = new int[] {mine[0] - 10}; if ((i & 15) == 0) deep(3, keep); }
        if (x != 3 + 7 * i || j != 1 || d != 1 + .5 * i || f != (i & 1023) || odd != ((i & 1) == 1) || mine[0] != 7 || s.length() != 1 || ((long[]) keep[(int) i & 3])[0] != i) return "round " + i + ": " + x + " " + j + " " + d + " " + f + " " + odd + " " + mine[0] + " " + s;
      }
      return Thread.holdsLock(lk) ? "still locked" : "steady";
    }
    public void run() { if (k == 0) { bad = once(); return; } while (!stop) { rounds++; if (work(k) != first) bad = "changed in round " + rounds; } }
  }

  static final Object GATE = new Object();
  static void snap(Prog[] ps, boolean take) throws Exception {
    Worker[] all = new Worker[ps.length * THREADS]; Parking[] ks = new Parking[ps.length];
    Runner[] run = {new Runner(1), new Runner(2), new Runner(0)}; for (Runner r : run) r.start();
    synchronized (GATE) {
      for (int i = 0; i < all.length; i++) {
        int p = i / THREADS;
        if (i % THREADS == 0) { ps[p].reset(); ks[p] = new Parking((ps[p].getClass().getName().hashCode() >>> 3) % 1000); }
        (all[i] = new Worker(ps[p], i % THREADS, ks[p])).start();
      }
      for (int still = 0; still < 3; ) { Thread.sleep(20); still = settled(all) ? still + 1 : 0; }
      if (take) { System.loadLibrary("snap"); line("restored " + Snap.take()); }
    }
    Thread.sleep(50); Runner.stop = true;
    for (Runner r : run) { r.join(); line(ps[0].getClass().getName() + ".runner" + r.k + " " + r.first + " " + r.bad); }
    for (Parking k : ks) synchronized (k) { k.open = true; k.notifyAll(); }
    // A thread that a lock never let go of keeps: said, and the others' answers too.
    long end = System.currentTimeMillis() + 60000;
    for (Worker w : all) while (w.isAlive() && System.currentTimeMillis() < end) { for (Worker x : all) LockSupport.unpark(x); w.join(5); }  // all: one may hold what the first needs
    for (Worker w : all) if (w.isAlive()) w.h.v("stuck");
    for (int i = 0; i < all.length; i++) {
      String c = all[i].p.getClass().getName();
      line(c + ".thread" + all[i].k + " " + Long.toHexString(all[i].h.h));
      if (i % THREADS == THREADS - 1) { H h = new H(); all[i].p.shared(h); line(c + ".shared " + Long.toHexString(h.h)); }
    }
  }
  /** Every thread waiting, or done. */
  static boolean settled(Thread[] all) {
    for (Thread t : all) if (t.getState() == Thread.State.RUNNABLE || t.getState() == Thread.State.NEW) return false;
    return true;
  }

  public static void main(String[] args) throws Exception {
    Prog[] ps = new Prog[args.length - 1];
    for (int i = 1; i < args.length; i++) ps[i - 1] = (Prog) Class.forName(args[i]).getDeclaredConstructor().newInstance();
    switch (args[0]) {
      case "run":
        for (Prog p : ps) {
          if (ONLY != null && !ONLY.startsWith(p.getClass().getName() + ".")) continue;
          run(p);
          if (p.threads() && (ONLY == null || ONLY.contains(".thread") || ONLY.endsWith(".shared"))) threads(p);
        }
        break;
      default: snap(ps, args[0].equals("snap"));
    }
    line("end");
  }
}
