import java.lang.classfile.*;
import java.lang.constant.*;
import java.lang.invoke.MethodHandles;
import java.lang.reflect.*;
import java.util.*;
import java.util.concurrent.*;

/**
 * Allocation, reference stores, class checks and monitors as the JIT compiles them (jit/translate_alloc.inc), and
 * every way out of the code in place. As JitProbeHot: each case runs ROUNDS times, so it is interpreted, resolved,
 * compiled and then compiled code, and its answers are folded into one line, which jit/test/jvm.sh compares with the
 * host JVM's; -Djit.stores, -Djit.arrays and -Djit.locks on and off.
 */
public class JitProbeAlloc {
  static final int ROUNDS = 400;
  interface Case { Object at(int i) throws Throwable; }
  static void run(String name, Case c) {
    long h = 7;
    for (int i = 0; i < ROUNDS; i++) {
      Object v;
      try { v = c.at(i); } catch (Throwable t) { v = t.getClass().getName(); }
      h = h * 31 + String.valueOf(v).hashCode();
      if (i == ROUNDS - 1) System.out.println(name + " " + h + " last " + v);
    }
  }
  static String where(Throwable t) { StackTraceElement e = t.getStackTrace()[0]; return t.getClass().getSimpleName() + "@" + e.getMethodName() + ":" + e.getLineNumber(); }

  // ---- stores into arrays of references
  interface I0 {} interface I1 extends I0 {} interface I2 {} interface I3 {} interface I4 {}
  static class A implements I1 { int x; A() {} A(int x) { this.x = x; } }
  static class B extends A implements I2, I3 { B(int x) { super(x); } }
  static final class C extends B implements I4 { C(int x) { super(x); } }
  static Object value(int i) {
    switch (i % 9) {
      case 0: return null; case 1: return new A(i); case 2: return new B(i); case 3: return new C(i); case 4: return "s" + i;
      case 5: return new int[] {i}; case 6: return new C[] {new C(i)}; case 7: return new Object[] {i}; default: return new B[2][1];
    }
  }
  static Object[] target(int i) {
    switch (i % 10) {
      case 0: return new Object[3]; case 1: return new A[3]; case 2: return new C[3]; case 3: return new I0[3]; case 4: return new I2[3];
      case 5: return new Object[3][]; case 6: return new A[3][]; case 7: return new I1[3][]; case 8: return new int[3][]; default: return new Cloneable[3];
    }
  }
  static void store(Object[] a, int i, Object v) { a[i] = v; }
  static Object stores(int i) {
    Object[] a = i % 97 == 96 ? null : target(i / 9); Object v = value(i);
    try { store(a, i % 13 == 12 ? -1 : i % 17 == 16 ? 3 : i % 3, v); }
    catch (RuntimeException e) { return where(e); }
    return a[i % 3] == v;
  }
  // The same class and array over and over, so that every way of the check is taken many times in a row.
  static int storesHot(int i) {
    Object[] o = new Object[8]; I2[] t = new I2[8]; I0[] z = new I0[8]; Object b = new B(i), c = new C(i); int bad = 0;
    for (int k = 0; k < 40; k++) {
      store(o, k & 7, k % 3 == 0 ? b : k % 3 == 1 ? "s" : t); store(t, k & 7, (k & 1) == 0 ? b : c); store(z, k & 7, (k & 1) == 0 ? c : b);
      try { store(t, 1, k % 5 == 0 ? (Object) new A(k) : t[0]); } catch (ArrayStoreException e) { bad++; }
    }
    for (int k = 0; k < 8; k++) if (o[k] == null || t[k] == null || z[k] == null) return -1;
    return bad;
  }
  // Old arrays given new objects, through every array class: a young collection must find them.
  static final Object[][] old = {new Object[32], new A[32], new I2[32]};
  static Object barriers(int i) {
    for (Object[] a : old) store(a, i & 31, new C(i));
    for (int k = 0; k < 3000; k++) new C(k);
    long sum = 0;
    for (Object[] a : old) for (Object v : a) if (v != null) sum += ((C) v).x;
    return sum;
  }

  // ---- casts and instanceof with interfaces and arrays of them: hits, misses, two interfaces in turn
  static Object checks(int i) {
    Object v = value(i); StringBuilder s = new StringBuilder();
    s.append(v instanceof I0).append(v instanceof I1).append(v instanceof I2).append(v instanceof I3).append(v instanceof I4).append(v instanceof Comparable)
        .append(v instanceof CharSequence).append(v instanceof Cloneable).append(v instanceof I2[]).append(v instanceof I4[]).append(v instanceof I2[][]).append(v instanceof java.io.Serializable);
    try { I2 a = (I2) v; s.append(a == v); I4 b = (I4) v; s.append(b == v); } catch (ClassCastException e) { s.append(where(e)); }
    try { I2[] a = (I2[]) v; s.append(a == v); } catch (ClassCastException e) { s.append(where(e)); }
    try { Comparable<?> a = (Comparable<?>) v; s.append(a == v); } catch (ClassCastException e) { s.append(where(e)); }
    return s;
  }

  // ---- new arrays: every type, lengths constant and not, negative, huge
  static Object newArrays(int n) {
    boolean[] z = new boolean[n]; byte[] b = new byte[n]; char[] c = new char[n]; short[] s = new short[n]; int[] i = new int[n]; long[] j = new long[n];
    float[] f = new float[n]; double[] d = new double[n]; String[] o = new String[n]; int[][] m = new int[n][]; I2[] t = new I2[n];
    long sum = 0;
    for (int k = 0; k < n; k++) sum += (z[k] ? 1 : 0) + b[k] + c[k] + s[k] + i[k] + j[k] + (long) f[k] + (long) d[k] + (o[k] == null ? 0 : 1) + (m[k] == null ? 0 : 1) + (t[k] == null ? 0 : 1);
    if (n > 0) { z[n - 1] = true; b[n - 1] = -1; c[n - 1] = 'c'; s[n - 1] = -2; i[n - 1] = -3; j[n - 1] = -4; f[n - 1] = 5; d[n - 1] = 6; o[n - 1] = "o"; m[n - 1] = i; t[n - 1] = new B(n); }
    return sum + " " + z.length + b.length + c.length + s.length + i.length + j.length + f.length + d.length + o.length + m.length + t.length + z.getClass() + b.getClass() + c.getClass() + s.getClass()
        + i.getClass() + j.getClass() + f.getClass() + d.getClass() + o.getClass() + m.getClass() + t.getClass() + (n > 0 ? o[n - 1] + m[n - 1][n - 1] + i[n - 1] + j[n - 1] : "");
  }
  static Object constantArrays(int i) {
    int[] a = new int[0], b = new int[1], c = new int[4], d = new int[5], e = new int[100]; long[] f = new long[0], g = new long[3]; byte[] h = new byte[7]; Object[] k = new Object[3], l = {i, "x", null, a}; double[] m = new double[17];
    b[0] = i; c[3] = i; d[4] = i; e[99] = i; g[2] = i; h[6] = (byte) i; k[2] = l; m[16] = i; // the last element of each, then all of them
    long sum = 0; for (int[] x : new int[][] {a, b, c, d, e}) for (int y : x) sum += y; for (long y : g) sum += y; for (byte y : h) sum += y; for (double y : m) sum += (long) y;
    return sum + " " + a.length + b.length + c.length + d.length + e.length + f.length + g.length + h.length + k.length + l.length + m.length + (k[0] == null) + (k[1] == null) + l[1];
  }
  static Object make(int kind, int n) { switch (kind) { case 0: return new int[n]; case 1: return new Object[n]; case 2: return new byte[n]; case 3: return new long[n]; case 4: return new A[n][]; default: return new boolean[n][n]; } }
  static final int[] sizes = {-1, Integer.MIN_VALUE, -7, 0x7fffffff, 0x00ffffff, 0x01000000, 3, 0};
  static Object badLengths(int i) {
    int n = sizes[i % sizes.length], kind = i / sizes.length % 6;
    if ((n == 0x00ffffff || n == 0x01000000) && (kind != 2 || i > 60)) n = 1 << 12;  // big enough for one of each kind
    if (kind == 5 && n > 1000) n = 9;
    try { return Array.getLength(make(kind, n)); }
    catch (NegativeArraySizeException e) { return where(e) + e.getMessage(); }
    catch (OutOfMemoryError e) { return "OutOfMemoryError"; }
  }
  // Constant lengths that fail.
  static Object negative(int i) { try { return new int[-1].length; } catch (NegativeArraySizeException e) { return where(e) + e.getMessage(); } }
  // A stale word in the buffer would show: it was full of ones before each collection.
  static Object zeroed(int i) {
    for (int k = 0; k < 200; k++) Arrays.fill(new long[k], -1L);
    long bad = 0;
    for (int k = 0; k < 200; k++) {
      for (byte v : new byte[k]) bad += v; for (long v : new long[k]) bad += v; for (Object v : new Object[k]) if (v != null) bad++;
      for (char v : new char[k * 5]) bad += v; int[] a = new int[4]; bad += a[0] + a[1] + a[2] + a[3];
    }
    return bad;
  }
  // Collections with live references in arrays just made, and in the frame while the next one is.
  static class Node { Object[] kids; int n; Node(Object[] kids, int n) { this.kids = kids; this.n = n; } }
  static Node tree(int depth, int n) { return depth == 0 ? new Node(new Object[0], n) : new Node(new Object[] {tree(depth - 1, 3 * n), new int[] {n, n + 1}, tree(depth - 1, 3 * n + 1), new String[depth]}, n); }
  static long sum(Node t) { if (t.kids.length == 0) return t.n; return t.n + sum((Node) t.kids[0]) + ((int[]) t.kids[1])[1] + sum((Node) t.kids[2]) + ((String[]) t.kids[3]).length; }
  static Node keep;
  static Object collected(int i) { Node t = tree(6, i); if (i % 10 == 0) keep = t; if (i % 100 == 50) System.gc(); return sum(t) + (keep == null ? 0 : sum(keep)); }

  // ---- monitors
  static int shared;
  static int plain(Object o, int i) { synchronized (o) { shared += i; } return shared; }
  static int recursive(Object o, int n) { synchronized (o) { return n == 0 ? shared : 1 + recursive(o, n - 1); } }
  static int nested(Object a, Object b, int i) {
    int t = i;
    synchronized (a) { t++; synchronized (b) { t *= 3; synchronized (a) { t += 5; } synchronized (b) { t ^= 7; synchronized (a) { t++; } } } synchronized (b) { t--; } }
    return t;
  }
  static int throwing(Object o, int i) {
    synchronized (o) { synchronized (JitProbeAlloc.class) { if (i % 3 == 0) throw new IllegalStateException("in"); if (i % 3 == 1) return 10 / (i % 2); shared++; } }
    return i;
  }
  static int caught(Object o, int i) {
    int t = 0;
    for (int k = 0; k < 5; k++) synchronized (o) { try { synchronized (o) { t += throwing(o, i + k); } } catch (RuntimeException e) { t += Thread.holdsLock(o) ? 100 : -100000; } }
    return t;
  }
  static Object locks(int i) {
    Object a = new Object(), b = i % 2 == 0 ? a : "b" + i; StringBuilder s = new StringBuilder();
    s.append(plain(a, i)).append(' ').append(recursive(a, i % 20)).append(' ').append(nested(a, b, i)).append(' ').append(caught(a, i));
    try { throwing(a, i); } catch (RuntimeException e) { s.append(where(e)); }
    try { plain(i % 50 == 49 ? null : a, i); } catch (NullPointerException e) { s.append(where(e)); }
    return s.append(Thread.holdsLock(a)).append(Thread.holdsLock(b));
  }
  // More monitors than the thread's lock stack holds, of one object and of several.
  static int many(Object[] o, int n) { if (n == o.length) return Thread.holdsLock(o[0]) ? 1 : 0; synchronized (o[n]) { return 1 + many(o, n + 1); } }
  static Object manyLocks(int i) {
    Object[] o = new Object[i % 30 + 1]; for (int k = 0; k < o.length; k++) o[k] = i % 3 == 0 && k > 0 ? o[k / 2] : new Object();
    int r = many(o, 0) + recursive(o[0], 40); boolean held = false; for (Object x : o) held |= Thread.holdsLock(x); return r + " " + held;
  }
  // The hash of an object that is locked, and locking one that has a hash; notify and wait need a real monitor.
  static Object hashes(int i) throws Exception {
    Object o = new Object(); int h, g; boolean held;
    if (i % 2 == 0) { synchronized (o) { h = System.identityHashCode(o); synchronized (o) { g = System.identityHashCode(o); } held = Thread.holdsLock(o); } }
    else { h = o.hashCode(); synchronized (o) { g = System.identityHashCode(o); held = Thread.holdsLock(o); } }
    synchronized (o) { o.notifyAll(); if (i % 8 == 0) o.wait(1); synchronized (o) { shared++; } }
    synchronized (o) { shared--; }
    return "" + (h == g && h == System.identityHashCode(o) && h == o.hashCode()) + held + Thread.holdsLock(o);
  }
  static Object notOwner(int i) { Object o = i % 2 == 0 ? new Object() : JitProbeAlloc.class; try { o.notify(); return "no"; } catch (IllegalMonitorStateException e) { synchronized (o) { o.notify(); return "IllegalMonitorStateException"; } } }

  static int contended; static final Object gate = new Object(); static final List<Object> sink = new ArrayList<>();
  static Object threads(int i) throws Exception {
    if (i % 20 != 19) return plain(gate, 0) * 0;
    contended = 0; int[] slot = new int[1]; boolean[] full = {false}; long[] got = {0};
    Thread[] all = new Thread[5];
    for (int t = 0; t < 3; t++) { int me = t; all[t] = new Thread(() -> { for (int k = 0; k < 3000; k++) { synchronized (gate) { contended++; if (k % 500 == me) synchronized (gate) { contended++; } } if (k % 100 == 0) Objects.requireNonNull(new Object[k + 1][3]); } }); }
    all[3] = new Thread(() -> { for (int k = 1; k <= 200; k++) synchronized (slot) { while (full[0]) try { slot.wait(); } catch (InterruptedException e) { return; } slot[0] = k; full[0] = true; slot.notifyAll(); } });
    all[4] = new Thread(() -> { for (int k = 1; k <= 200; k++) synchronized (slot) { while (!full[0]) try { slot.wait(); } catch (InterruptedException e) { return; } got[0] = got[0] * 3 + slot[0]; full[0] = false; slot.notifyAll(); } });
    for (Thread t : all) t.start(); for (Thread t : all) t.join();
    return contended + " " + got[0] + " " + plain(gate, 0) * 0 + Thread.holdsLock(gate);
  }

  // Unstructured locking, which javac does not write: monitors released in the wrong order, one not held, one kept
  // at the return, one taken in a loop.
  static final Method[] odd = new Method[5];
  static void generate() throws Exception {
    ClassDesc me = ClassDesc.of("JitProbeAllocOdd"), object = ConstantDescs.CD_Object; MethodTypeDesc two = MethodTypeDesc.of(ConstantDescs.CD_int, object, object);
    int flags = ClassFile.ACC_PUBLIC | ClassFile.ACC_STATIC;
    byte[] b = ClassFile.of().build(me, c -> c
        .withMethodBody("crossed", two, flags, x -> x.aload(0).monitorenter().aload(1).monitorenter().aload(0).monitorexit().aload(1).monitorexit().iconst_1().ireturn())
        .withMethodBody("notHeld", two, flags, x -> x.aload(0).monitorenter().aload(0).monitorexit().aload(1).monitorexit().iconst_2().ireturn())
        .withMethodBody("kept", two, flags, x -> x.aload(0).monitorenter().aload(1).monitorenter().aload(1).monitorexit().iconst_3().ireturn())
        .withMethodBody("keptThrowing", two, flags, x -> x.aload(0).monitorenter().aconst_null().athrow())
        .withMethodBody("recursiveCrossed", two, flags, x -> x.aload(0).monitorenter().aload(1).monitorenter().aload(0).monitorenter().aload(1).monitorexit().aload(0).monitorexit().aload(0).monitorexit().iconst_4().ireturn()));
    Class<?> k = MethodHandles.lookup().defineClass(b); int n = 0;
    for (String name : new String[] {"crossed", "notHeld", "kept", "keptThrowing", "recursiveCrossed"}) odd[n++] = k.getMethod(name, Object.class, Object.class);
  }
  static Object unstructured(int i) throws Throwable {
    Object a = new Object(), b = i % 3 == 0 ? a : new Object(); StringBuilder s = new StringBuilder();
    for (Method m : odd) {
      try { s.append(m.invoke(null, a, b)); } catch (InvocationTargetException e) { s.append(e.getCause().getClass().getSimpleName()); }
      s.append(Thread.holdsLock(a)).append(Thread.holdsLock(b)).append(' ');
    }
    return s;
  }

  public static void main(String[] args) throws Exception {
    generate();
    run("stores", i -> stores(i));
    run("storesHot", i -> storesHot(i));
    run("barriers", i -> barriers(i));
    run("checks", i -> checks(i));
    run("newArrays", i -> newArrays(i % 41 == 40 ? 3000 : i % 41));
    run("constantArrays", i -> constantArrays(i));
    run("badLengths", i -> badLengths(i));
    run("negative", i -> negative(i));
    run("zeroed", i -> zeroed(i));
    run("collected", i -> collected(i));
    run("locks", i -> locks(i));
    run("manyLocks", i -> manyLocks(i));
    run("hashes", i -> hashes(i));
    run("notOwner", i -> notOwner(i));
    run("threads", i -> threads(i));
    run("unstructured", i -> unstructured(i));
  }
}
