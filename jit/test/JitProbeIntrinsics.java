import java.lang.invoke.*;
import java.lang.ref.*;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;
import java.util.zip.*;
import jdk.internal.misc.Unsafe;

/**
 * JDK methods the JIT compiles in place or as a C function (jit/translate_intrinsics.inc,
 * jit_intrinsics.inline.hpp), and volatile fields, at the values where they could go wrong. As JitProbeHot:
 * every case runs ROUNDS times, its answers folded into one line. Needs java.base/jdk.internal.misc exported.
 */
public class JitProbeIntrinsics {
  static final int ROUNDS = 300;
  static final Unsafe U = Unsafe.getUnsafe();
  static final boolean HOST = !System.getProperty("java.vm.name", "").contains("Zero");
  static final String EACH = System.getProperty("each");  // -Deach=<case>: its answer in every round
  interface Case { Object at(int i) throws Throwable; }
  static void run(String name, Case c) {
    long h = 7;
    for (int i = 0; i < ROUNDS; i++) {
      Object v;
      try { v = c.at(i); } catch (Throwable t) { v = t + where(t); }
      h = h * 31 + String.valueOf(v).hashCode();
      if (name.equals(EACH)) System.out.println(i + " " + v);
      if (i == ROUNDS - 1) System.out.println(name + " " + h + " last " + v);
    }
  }
  // The methods of an exception's trace, down to this class's.
  static String where(Throwable t) {
    StringBuilder b = new StringBuilder();
    for (StackTraceElement e : t.getStackTrace()) {
      b.append(" < ").append(e.getClassName()).append('.').append(e.getMethodName());
      if (e.getClassName().startsWith("JitProbe")) { b.append(':').append(e.getLineNumber()); break; }
    }
    return b.toString();
  }
  static long mix(long h, long v) { return h * 1000003 + v; }
  static long mix(long h, double v) { return mix(h, Double.doubleToLongBits(v)); }
  static long mix(long h, float v) { return mix(h, (long) Float.floatToIntBits(v)); }

  // ---- Unsafe
  static final long B0 = Unsafe.ARRAY_BYTE_BASE_OFFSET;
  static byte[] pattern(int n, int seed) { byte[] a = new byte[n]; for (int i = 0; i < n; i++) a[i] = (byte) (seed * 31 + i * 77 + (i >> 3)); return a; }
  // Plain accesses at any offset of a byte[], and of memory outside the heap: the same bytes. Not longs and
  // doubles: this engine's natives, which run until the code is compiled, want those aligned.
  static long plain(Object base, long at, int i) {
    long h = 0;
    for (int k = 0; k < 9; k++) {
      long p = at + k;
      h = mix(h, U.getByte(base, p)); h = mix(h, U.getShort(base, p)); h = mix(h, U.getChar(base, p)); h = mix(h, U.getInt(base, p));
      h = mix(h, U.getFloat(base, p)); h = mix(h, U.getBoolean(base, p) ? 1 : 0);
      h = mix(h, U.getIntUnaligned(base, p)); h = mix(h, U.getLongUnaligned(base, p)); h = mix(h, U.getShortUnaligned(base, p)); h = mix(h, U.getCharUnaligned(base, p));
      h = mix(h, U.getIntUnaligned(base, p, true)); h = mix(h, U.getLongUnaligned(base, p, true));
    }
    U.putByte(base, at + i % 5, (byte) i); U.putShort(base, at + 7, (short) (i * 1001)); U.putChar(base, at + 9, (char) (i * 7001)); U.putInt(base, at + 13, i * 123456789);
    U.putLongUnaligned(base, at + 17, i * 1234567890123457L); U.putFloat(base, at + 27, i / 3f); U.putBoolean(base, at + 39, (i & 1) != 0);
    U.putIntUnaligned(base, at + 41, ~i); U.putLongUnaligned(base, at + 45, ~(long) i << 20); U.putShortUnaligned(base, at + 53, (short) i); U.putCharUnaligned(base, at + 55, (char) i);
    for (int k = 0; k < 64; k++) h = mix(h, U.getByte(base, at + k));
    return h;
  }
  static Object unsafe(int i) {
    byte[] a = pattern(80, i);
    long m = U.allocateMemory(80);
    for (int k = 0; k < 80; k++) U.putByte(m + k, a[k]);
    long x = plain(a, B0 + i % 8, i), y = plain(null, m + i % 8, i), z = U.getLongUnaligned(null, m + 3) + U.getInt(m + 5);
    U.putLong(m + i % 9 * 8, x); U.putDouble(m + 72, i / 7d); z = mix(mix(z, U.getLong(m + i % 9 * 8)), U.getDouble(null, m + 72)) + U.getLong(m + 16);
    U.freeMemory(m);
    return x + " " + (x == y) + z;
  }
  static class Cells { byte b; short s; int i; long j; Object o; boolean z; char c; float f; double d; }
  static final long CB = U.objectFieldOffset(Cells.class, "b"), CS = U.objectFieldOffset(Cells.class, "s"), CI = U.objectFieldOffset(Cells.class, "i"), CJ = U.objectFieldOffset(Cells.class, "j"),
      CO = U.objectFieldOffset(Cells.class, "o"), CZ = U.objectFieldOffset(Cells.class, "z"), CC = U.objectFieldOffset(Cells.class, "c"), CF = U.objectFieldOffset(Cells.class, "f"), CD = U.objectFieldOffset(Cells.class, "d");
  static Object ordered(int i) {
    Cells c = new Cells();
    long h = 0;
    U.putByteVolatile(c, CB, (byte) (i * 5)); U.putShortVolatile(c, CS, (short) (i * 777)); U.putIntVolatile(c, CI, i * 99999999); U.putLongVolatile(c, CJ, i * -99999999999L);
    U.putBooleanVolatile(c, CZ, (i & 1) != 0); U.putCharVolatile(c, CC, (char) (i * 777)); U.putFloatVolatile(c, CF, i % 9 == 0 ? Float.NaN : -i / 3f); U.putDoubleVolatile(c, CD, i % 9 == 0 ? -0.0 : i / 3d);
    h = mix(h, U.getByteVolatile(c, CB)); h = mix(h, U.getShortVolatile(c, CS)); h = mix(h, U.getIntVolatile(c, CI)); h = mix(h, U.getLongVolatile(c, CJ));
    h = mix(h, U.getBooleanVolatile(c, CZ) ? 1 : 0); h = mix(h, U.getCharVolatile(c, CC)); h = mix(h, U.getFloatVolatile(c, CF)); h = mix(h, U.getDoubleVolatile(c, CD));
    U.putByteRelease(c, CB, (byte) (c.b + 1)); U.putIntRelease(c, CI, c.i + 1); U.putLongOpaque(c, CJ, c.j + 1); U.putReferenceRelease(c, CO, "r" + i); U.putDoubleOpaque(c, CD, c.d + 1);
    h = mix(h, U.getByteAcquire(c, CB)); h = mix(h, U.getIntOpaque(c, CI)); h = mix(h, U.getLongAcquire(c, CJ)); h = mix(h, U.getDoubleAcquire(c, CD)); h = mix(h, U.getReferenceOpaque(c, CO).hashCode());
    U.fullFence(); U.loadFence(); U.storeFence(); U.storeStoreFence();
    // Exchanges: hits, misses, wrap-around, signs.
    byte b0 = c.b; short s0 = c.s; int i0 = c.i; long j0 = c.j; Object o0 = c.o, o1 = "n" + i;
    h = mix(h, (U.compareAndSetByte(c, CB, b0, (byte) -i) ? 1 : 0) + (U.compareAndSetByte(c, CB, b0, (byte) 3) ? 2 : 0));
    h = mix(h, (U.compareAndSetShort(c, CS, s0, (short) -i) ? 1 : 0) + (U.compareAndSetShort(c, CS, (short) (c.s + 1), (short) 3) ? 2 : 0));
    h = mix(h, (U.compareAndSetInt(c, CI, i0, -i) ? 1 : 0) + (U.compareAndSetInt(c, CI, i0, 3) ? 2 : 0));
    h = mix(h, (U.compareAndSetLong(c, CJ, j0, -i) ? 1 : 0) + (U.compareAndSetLong(c, CJ, j0 ^ 1L << 40, 3) ? 2 : 0));
    h = mix(h, (U.compareAndSetReference(c, CO, o0, o1) ? 1 : 0) + (U.compareAndSetReference(c, CO, o0, null) ? 2 : 0) + (c.o == o1 ? 4 : 0));
    h = mix(h, U.compareAndExchangeByte(c, CB, c.b, (byte) (i * 3))); h = mix(h, U.compareAndExchangeByte(c, CB, (byte) (c.b + 1), (byte) 9));
    h = mix(h, U.compareAndExchangeShort(c, CS, c.s, (short) (i * 3000))); h = mix(h, U.compareAndExchangeInt(c, CI, c.i, i * 3)); h = mix(h, U.compareAndExchangeLong(c, CJ, c.j, i * 3L << 33));
    h = mix(h, U.compareAndExchangeReference(c, CO, o1, o0) == o1 ? 1 : 0); h = mix(h, U.compareAndExchangeReference(c, CO, o1, "x") == o0 ? 1 : 0);
    h = mix(h, U.getAndAddByte(c, CB, (byte) 200)); h = mix(h, U.getAndAddShort(c, CS, (short) 40000)); h = mix(h, U.getAndAddInt(c, CI, Integer.MAX_VALUE)); h = mix(h, U.getAndAddLong(c, CJ, Long.MAX_VALUE));
    h = mix(h, U.getAndSetByte(c, CB, (byte) -1)); h = mix(h, U.getAndSetShort(c, CS, (short) -2)); h = mix(h, U.getAndSetInt(c, CI, -3)); h = mix(h, U.getAndSetLong(c, CJ, -4)); h = mix(h, U.getAndSetReference(c, CO, null).hashCode());
    h = mix(h, U.weakCompareAndSetIntPlain(c, CI, -3, i) ? 1 : 0);
    return h + " " + c.b + c.s + c.i + c.j + c.o + c.z + (int) c.c + c.f + c.d;
  }
  static long noUnsafe(Unsafe u, int i) {
    byte[] a = {1, 2, 3, 4, 5, 6, 7, 8};
    switch (i % 6) {
      case 0: return u.getInt(a, B0);
      case 1: u.putByte(a, B0, (byte) 9); return a[0];
      case 2: return u.getIntVolatile(a, B0);
      case 3: return u.compareAndSetInt(a, B0, 0, 1) ? 1 : 0;
      case 4: u.fullFence(); return 5;
      default: return U.getInt(a, B0);
    }
  }

  // ---- references kept by old objects: a store must be seen by the next young collection
  static final class Node { volatile Object v; Object plain; Node next; static volatile Object root; }
  static final Node OLD = new Node();
  static final Object[] OLD_ARRAY = new Object[600];
  static final long NV = U.objectFieldOffset(Node.class, "v"), NP = U.objectFieldOffset(Node.class, "plain");
  static final AtomicReference<Object> ATOMIC = new AtomicReference<>();
  static int garbage(int n) { int t = 0; for (int i = 0; i < n; i++) t += new int[2000].length; return t; }
  static Object cards(int i) {
    int[] young = {i, -i};
    switch (i % 8) {
      case 0: OLD.v = young; break;
      case 1: U.putReference(OLD, NP, young); break;
      case 2: U.compareAndSetReference(OLD, NV, OLD.v, young); break;
      case 3: U.getAndSetReference(OLD, NP, young); break;
      case 4: Node.root = young; break;
      case 5: System.arraycopy(new Object[] {young, young, young}, 0, OLD_ARRAY, 17 * i % 590, 3); break;
      case 6: U.putReferenceRelease(OLD, NP, young); break;
      default: ATOMIC.set(young);
    }
    young = null;
    if (i % 10 == 9) garbage(600);
    if (i % 100 == 99) System.gc();
    long h = 0;
    for (Object o : new Object[] {OLD.v, OLD.plain, Node.root, ATOMIC.get(), OLD_ARRAY[17 * (i - i % 8 + 5) % 590 + 1]}) h = mix(h, o == null ? 1 : ((int[]) o)[0] * 7L + ((int[]) o)[1]);
    return h;
  }

  // ---- volatile fields
  static volatile boolean vz; static volatile byte vb; static volatile char vc; static volatile short vs; static volatile int vi; static volatile long vj; static volatile float vf; static volatile double vd; static volatile String vo;
  static class Vol { volatile boolean z; volatile byte b; volatile char c; volatile short s; volatile int i; volatile long j; volatile float f; volatile double d; volatile Object o; int after; Object get() { return o; } int twice() { return i + i; } }
  static Object volatiles(int i) {
    Vol v = i % 7 == 6 ? null : new Vol();
    vz = (i & 1) != 0; vb = (byte) (i * 7); vc = (char) (i * 901); vs = (short) (i * 701); vi = i * 123456789; vj = i * 1234567890123L; vf = i / 3f; vd = i % 5 == 0 ? Double.NaN : i / 7d; vo = "s" + i;
    String r = vz + " " + vb + " " + (int) vc + " " + vs + " " + vi + " " + vj + " " + vf + " " + vd + " " + vo;
    vi++; vj -= 3; vs += 40000; vb *= 3;
    r += " " + vi + vj + vs + vb;
    try { v.z = vz; } catch (NullPointerException e) { r += where(e); }
    try { v.o = r; } catch (NullPointerException e) { r += where(e); }
    try { r += v.j; } catch (NullPointerException e) { r += where(e); }
    v.b = vb; v.c = vc; v.s = vs; v.i = vi; v.j = vj; v.f = vf; v.d = vd; v.after = 5;
    return r + v.z + v.b + (int) v.c + v.s + v.i + v.j + v.f + v.d + v.o + v.after + v.get() + v.twice();
  }

  // ---- threads, hashes, classes, references
  static boolean me(Thread t) { return Thread.currentThread() == t; }
  static Object threads(int i) throws Exception {
    boolean[] ok = new boolean[3];
    Thread t = new Thread(() -> { boolean all = true; for (int k = 0; k < 30; k++) all &= me(Thread.currentThread()) && Thread.currentThread().getName().equals("probe"); ok[0] = all; }, "probe");
    if (i % 20 == 0) { t.start(); t.join(); } else ok[0] = true;
    ok[1] = me(Thread.currentThread()); ok[2] = !me(t);
    return ok[0] + " " + ok[1] + ok[2];
  }
  static class Same { @Override public int hashCode() { return 42; } }
  static int hashOf(Object o) { return o.hashCode(); }
  static Object hashes(int i) throws Exception {
    Object o = new Object(), s = new Same();
    int a, b, c, d;
    if (i % 3 == 0) { a = System.identityHashCode(o); synchronized (o) { b = System.identityHashCode(o); if (i % 30 == 0) o.wait(1); c = hashOf(o); } }
    else if (i % 3 == 1) { synchronized (o) { if (i % 30 == 1) o.wait(1); a = hashOf(o); b = o.hashCode(); } c = System.identityHashCode(o); }
    else { a = o.hashCode(); b = hashOf(o); c = System.identityHashCode(o); }
    if (i % 50 == 0) System.gc();
    d = System.identityHashCode(o);
    String r = (a == b) + "" + (b == c) + (c == d) + (a != 0) + System.identityHashCode(null) + hashOf(s) + (System.identityHashCode(s) == System.identityHashCode(s)) + hashOf("s" + i) + hashOf(i);
    return r + (i % 10 == 9 ? hashOf(null) : 0);
  }
  static final Class<?>[] CLASSES = {Object.class, String.class, int.class, void.class, Comparable.class, Object[].class, int[].class, Integer[].class, Number[].class, Cloneable.class, Integer.class, Number.class, Comparable[].class, int[][].class, Vol.class};
  static Object classes(int i) {
    Object[] vs = {null, "s", i, new int[1], new Integer[0], new Object[0], new int[0][], new Vol(), new String[0], (long) i};
    int h = 0;
    for (Class<?> c : CLASSES) for (Object v : vs) h = 3 * h + (c.isInstance(v) ? 1 : 0);
    for (Class<?> c : CLASSES) for (Class<?> d : CLASSES) h = 3 * h + (c.isAssignableFrom(d) ? 1 : 0);
    Object x = CLASSES[i % CLASSES.length] == int.class ? "none" : vs[i % vs.length];
    if (i % 6 == 5) { Class<?> none = null; return none.isInstance(x); }
    if (i % 6 == 4) return CLASSES[1].isAssignableFrom(null);
    x = CLASSES[i % CLASSES.length].cast(x);
    return h + " " + (x == null ? null : x.getClass());
  }
  static Object references(int i) {
    Object o = new int[] {i}, p = new int[1];
    WeakReference<Object> w = new WeakReference<>(o); SoftReference<Object> s = new SoftReference<>(o); PhantomReference<Object> f = new PhantomReference<>(o, new ReferenceQueue<>());
    String r = (w.get() == o) + "" + (s.get() == o) + (f.get() == null) + w.refersTo(o) + w.refersTo(p) + w.refersTo(null) + f.refersTo(o);
    if (i % 50 == 0) System.gc();
    r += (w.get() == o) + "" + w.refersTo(o) + ((int[]) o)[0];
    w.clear(); f.clear();
    r += w.get() + "" + w.refersTo(null) + f.refersTo(o);
    if (i % 8 == 7) { w = null; return w.get(); }
    return r;
  }
  static Object indices(int i) {
    int[] is = {0, 1, -1, i, Integer.MAX_VALUE, Integer.MIN_VALUE, 10}, ls = {0, 1, 10, -1, Integer.MAX_VALUE, Integer.MIN_VALUE};
    int x = is[i % 7], n = ls[i / 7 % 6];
    if ((i & 1) == 0) return Objects.checkIndex(x, n) + Objects.checkIndex(3, 4);
    return Objects.checkIndex((long) x, (long) n << 3) + Objects.checkFromIndexSize(1, 2, 3);
  }

  // ---- numbers
  static final double[] DS = {0.0, -0.0, 1, -1, 0.5, -0.5, 1.5, 2.5, -2.5, 0.49999999999999994, Double.NaN, Double.POSITIVE_INFINITY, Double.NEGATIVE_INFINITY, Double.MIN_VALUE, -Double.MIN_VALUE, Double.MAX_VALUE, -Double.MAX_VALUE,
      Double.MIN_NORMAL, 4503599627370497.5, 9007199254740993.0, 1e300, 1e-300, Math.PI, Math.PI / 2, Math.E, 710, -746, 1e10, 2, 3, 10, 1000};
  static Object doubles(int i) {
    double x = i < 32 ? DS[i] : DS[i % 32] * (i - 150) / 7, y = DS[(i * 7 + 3) % 32], z = DS[(i * 11 + 5) % 32];
    float a = (float) x, b = (float) y;
    long h = 0;
    h = mix(h, Math.sqrt(x)); h = mix(h, Math.abs(x)); h = mix(h, Math.floor(x)); h = mix(h, Math.ceil(x)); h = mix(h, Math.rint(x)); h = mix(h, Math.min(x, y)); h = mix(h, Math.max(x, y));
    h = mix(h, Math.min(x, -x)); h = mix(h, Math.max(-0.0, 0.0)); h = mix(h, Math.min(0.0, -0.0)); h = mix(h, Math.copySign(x, y == y ? y : 1)); h = mix(h, Math.fma(x, y, z)); h = mix(h, Math.fma(x, x, -x * x));
    h = mix(h, Math.abs(a)); h = mix(h, Math.min(a, b)); h = mix(h, Math.max(a, b)); h = mix(h, Math.min(0f, -0f)); h = mix(h, Math.copySign(a, b == b ? b : 1)); h = mix(h, Math.fma(a, b, (float) z)); h = mix(h, Math.fma(a, a, -a * a));
    h = mix(h, StrictMath.sqrt(x)); h = mix(h, StrictMath.max(x, z)); h = mix(h, StrictMath.min(a, b)); h = mix(h, Math.round(x)); h = mix(h, Math.round(a)); h = mix(h, Math.signum(x)); h = mix(h, (float) Math.sqrt(a));
    return h;
  }
  // This engine's Math functions are fdlibm's to the bit, as StrictMath's; HotSpot's may differ within their spec.
  static double sin(double x) { return HOST ? StrictMath.sin(x) : Math.sin(x); }
  static double cos(double x) { return HOST ? StrictMath.cos(x) : Math.cos(x); }
  static double tan(double x) { return HOST ? StrictMath.tan(x) : Math.tan(x); }
  static double log(double x) { return HOST ? StrictMath.log(x) : Math.log(x); }
  static double log10(double x) { return HOST ? StrictMath.log10(x) : Math.log10(x); }
  static double exp(double x) { return HOST ? StrictMath.exp(x) : Math.exp(x); }
  static double pow(double x, double y) { return HOST ? StrictMath.pow(x, y) : Math.pow(x, y); }
  static Object fdlibm(int i) {
    long h = 0;
    Random r = new Random(i);
    for (int k = 0; k < 40; k++) {
      double x = k == 0 ? DS[i % 32] : k < 10 ? r.nextDouble() * 100 - 50 : k < 20 ? r.nextGaussian() * 1e6 : k < 30 ? r.nextDouble() * 2 - 1 : Double.longBitsToDouble(r.nextLong());
      double y = k == 0 ? DS[i * 7 % 32] : k < 20 ? r.nextInt(20) - 10 : r.nextDouble() * 6 - 3;
      h = mix(h, sin(x)); h = mix(h, cos(x)); h = mix(h, tan(x)); h = mix(h, log(x)); h = mix(h, log(Math.abs(x))); h = mix(h, log10(Math.abs(x))); h = mix(h, exp(x)); h = mix(h, exp(y));
      h = mix(h, pow(x, y)); h = mix(h, pow(Math.abs(x), y)); h = mix(h, pow(2, y)); h = mix(h, pow(10, (int) y));
    }
    return h;
  }
  static Object checksums(int i) {
    byte[] a = pattern(i * 3, i); long h = 0;
    for (Checksum c : new Checksum[] {new CRC32(), new CRC32C()}) {
      c.update(a, i % 7 * a.length / 9, a.length / 3); h = mix(h, c.getValue()); c.update(i * 77); h = mix(h, c.getValue()); c.update(a, 0, a.length); h = mix(h, c.getValue());
      ByteBuffer b = ByteBuffer.allocateDirect(a.length); b.put(a).flip(); if (i > 3) b.position(i % 5); c.update(b); h = mix(h, c.getValue()); c.update(ByteBuffer.wrap(a)); h = mix(h, c.getValue());
      if (i % 4 == 3) try { c.update(a, 1, a.length); } catch (ArrayIndexOutOfBoundsException e) { h = mix(h, 1); }
    }
    return h;
  }
  static Object clocks(int i) {
    long n = System.nanoTime(), m = System.currentTimeMillis(); boolean ok = true;
    for (int k = 0; k < 20; k++) { long n2 = System.nanoTime(), m2 = System.currentTimeMillis(); ok &= n2 >= n && n2 - n < 60_000_000_000L && m2 >= m && m2 - m < 60_000 && m2 > 1_700_000_000_000L; n = n2; m = m2; }
    return ok;
  }
  static final long[] LS = {0, 1, -1, Long.MIN_VALUE, Long.MAX_VALUE, Integer.MIN_VALUE, Integer.MAX_VALUE, 1L << 31, 1L << 32, 0x0123456789abcdefL};
  static Object numbers(int i) {
    long x = i < 10 ? LS[i] : i * 0x9e3779b97f4a7c15L >>> i % 60, y = LS[i * 3 % 10];
    int a = (int) x, b = (int) y;
    long h = 0;
    h = mix(h, Long.numberOfLeadingZeros(x)); h = mix(h, Long.numberOfTrailingZeros(x)); h = mix(h, Long.bitCount(x)); h = mix(h, Long.reverse(x)); h = mix(h, Long.reverseBytes(x)); h = mix(h, Long.highestOneBit(x));
    h = mix(h, Integer.numberOfLeadingZeros(a)); h = mix(h, Integer.numberOfTrailingZeros(a)); h = mix(h, Integer.bitCount(a)); h = mix(h, Integer.reverse(a)); h = mix(h, Integer.reverseBytes(a));
    h = mix(h, Character.reverseBytes((char) a)); h = mix(h, Short.reverseBytes((short) a)); h = mix(h, Math.abs(a)); h = mix(h, Math.abs(x)); h = mix(h, Math.min(a, b)); h = mix(h, Math.max(a, b)); h = mix(h, Math.min(x, y)); h = mix(h, Math.max(x, y));
    h = mix(h, Math.multiplyHigh(x, y)); h = mix(h, Integer.compareUnsigned(a, b)); h = mix(h, Long.compareUnsigned(x, y)); h = mix(h, Integer.rotateLeft(a, i)); h = mix(h, Integer.compress(a, b)); h = mix(h, Long.expand(x, y));
    if (i % 5 == 4) h = mix(h, Math.addExact(a, b)); if (i % 5 == 3) h = mix(h, i % 10 == 3 ? a / (i - i) : Integer.divideUnsigned(a, 7)); if (i % 5 == 2) h = mix(h, Math.multiplyExact(x, y));
    return h;
  }

  // ---- arraycopy
  interface Shape {} static class Dot implements Shape { final int at; Dot(int at) { this.at = at; } } static class Big extends Dot { Big(int at) { super(at); } }
  static Object copies(int i) {
    int n = i % 70 + 1, len = i * 13 % n, from = (n - len) * (i % 3) / 2, to = (n - len) * ((i + 1) % 3) / 2;
    byte[] b = new byte[n]; char[] c = new char[n]; short[] s = new short[n]; int[] a = new int[n]; long[] j = new long[n]; float[] f = new float[n]; double[] d = new double[n]; boolean[] z = new boolean[n]; Integer[] o = new Integer[n];
    for (int k = 0; k < n; k++) { b[k] = (byte) (k * 7); c[k] = (char) (k * 700); s[k] = (short) (k * 701); a[k] = k * 77777; j[k] = k * 7777777777L; f[k] = k; d[k] = k; z[k] = k % 3 == 0; o[k] = k; }
    byte[] b2 = new byte[n]; long[] j2 = new long[n]; Object[] o2 = new Object[n]; Number[] o3 = new Number[n];
    System.arraycopy(b, from, b2, to, len); System.arraycopy(j, from, j2, to, len); System.arraycopy(o, from, o2, to, len); System.arraycopy(o, from, o3, to, len);
    // Overlapping, either way.
    System.arraycopy(b, from, b, to, len); System.arraycopy(c, from, c, to, len); System.arraycopy(s, from, s, to, len); System.arraycopy(a, from, a, to, len); System.arraycopy(j, from, j, to, len);
    System.arraycopy(f, from, f, to, len); System.arraycopy(d, from, d, to, len); System.arraycopy(z, from, z, to, len); System.arraycopy(o, from, o, to, len);
    return "" + Arrays.hashCode(b) + Arrays.hashCode(c) + Arrays.hashCode(s) + Arrays.hashCode(a) + Arrays.hashCode(j) + Arrays.hashCode(f) + Arrays.hashCode(d) + Arrays.hashCode(z) + Arrays.hashCode(o)
        + Arrays.hashCode(b2) + Arrays.hashCode(j2) + Arrays.hashCode(o2) + Arrays.hashCode(o3);
  }
  static Object wrongCopies(int i) {
    int[] a = {1, 2, 3, 4, 5, 6, 7, 8}; Object[] o = {new Big(1), new Big(2), new Dot(3), new Big(4)}; Big[] b = new Big[4]; Shape[] s = new Shape[4]; Object ro = o, rs = "s";
    String r = "";
    try {
      switch (i % 22) {
        case 0: System.arraycopy(null, 0, a, 0, 0); break; case 1: System.arraycopy(a, 0, null, 0, 0); break;
        case 2: System.arraycopy(a, -1, a, 0, 1); break; case 3: System.arraycopy(a, 0, a, -1, 1); break; case 4: System.arraycopy(a, 0, a, 0, -1); break;
        case 5: System.arraycopy(a, 5, a, 0, 4); break; case 6: System.arraycopy(a, 0, a, 5, 4); break; case 7: System.arraycopy(a, Integer.MAX_VALUE, a, 1, 2); break;
        case 8: System.arraycopy(a, 1, a, Integer.MAX_VALUE, Integer.MAX_VALUE); break; case 9: System.arraycopy(a, 8, a, 8, 0); break; case 10: System.arraycopy(a, 9, a, 0, 0); break;
        case 11: System.arraycopy(a, 0, new long[8], 0, 1); break; case 12: System.arraycopy(a, 0, ro, 0, 0); break; case 13: System.arraycopy(rs, 0, ro, 0, 0); break; case 14: System.arraycopy(ro, 0, rs, 0, 0); break;
        case 15: System.arraycopy(o, 0, b, 0, 4); break;  // ArrayStoreException at the third: two copied
        case 16: System.arraycopy(o, 0, s, 0, 4); break; case 17: System.arraycopy(new boolean[2], 0, new byte[2], 0, 1); break;
        case 18: System.arraycopy(new int[2][], 0, o, 0, 2); break; case 19: System.arraycopy(new Object[4], 0, b, 0, 4); break; case 20: System.arraycopy(o, 0, new int[4][], 0, 2); break;
        default: System.arraycopy(b, 0, s, 1, 3);
      }
    } catch (RuntimeException e) { r = e + where(e); }
    for (Big x : b) r += x == null ? "-" : x.at; for (Shape x : s) r += x == null ? "-" : ((Dot) x).at; for (Object x : o) r += x == null ? "-" : x instanceof Dot d ? d.at : "?";
    return r + Arrays.toString(a);
  }

  // ---- loops over arrays: strings of both encodings, comparisons, hashes
  static String text(int n, int at, char c) { StringBuilder b = new StringBuilder(); for (int k = 0; k < n; k++) b.append(k == at ? c : (char) ('a' + k * 7 % 26)); return b.toString(); }
  static final char[] CS2 = {'!', '\u007f', '\u0080', '\u00ff', '\u0100', '\u4e2d', '\ud800'};
  static Object strings(int i) {
    int n = i % 75; char c = CS2[i % 7];
    String s = text(n, i * 5 % 80, c), t = text(n, i * 3 % 80, CS2[(i + 1) % 7]), u = text(n / 2 + 1, -1, c), same = new String(s);
    long h = s.hashCode(); byte[] utf8 = s.getBytes(StandardCharsets.UTF_8), latin = s.getBytes(StandardCharsets.ISO_8859_1), ascii = s.getBytes(StandardCharsets.US_ASCII);
    h = mix(h, s.equals(t) ? 1 : 0); h = mix(h, s.equals(same) ? 1 : 0); h = mix(h, s.compareTo(t)); h = mix(h, s.compareTo(u)); h = mix(h, u.compareTo(s)); h = mix(h, t.compareToIgnoreCase(s));
    h = mix(h, s.indexOf(c)); h = mix(h, s.indexOf('z')); h = mix(h, s.indexOf(c, n / 2)); h = mix(h, s.indexOf(0x1f600)); h = mix(h, s.lastIndexOf('h')); h = mix(h, s.indexOf(s.substring(n / 3, n / 2))); h = mix(h, s.indexOf("" + c + 'q')); h = mix(h, s.contains(u) ? 1 : 0); h = mix(h, s.indexOf("", 3));
    h = mix(h, Arrays.hashCode(utf8)); h = mix(h, Arrays.hashCode(latin)); h = mix(h, Arrays.hashCode(ascii)); h = mix(h, new String(utf8, StandardCharsets.UTF_8).hashCode()); h = mix(h, new String(latin, StandardCharsets.ISO_8859_1).hashCode());
    char[] cs = s.toCharArray(); h = mix(h, new String(cs).hashCode()); h = mix(h, Arrays.hashCode(cs)); char[] into = new char[n + 3]; s.getChars(n / 4, n, into, 2); h = mix(h, Arrays.hashCode(into));
    StringBuilder b = new StringBuilder("xy"); b.append(s).append(cs, 0, n / 2).insert(1, t).append('\u4e2d').append(u); h = mix(h, b.toString().hashCode()); h = mix(h, b.indexOf("\u4e2d")); h = mix(h, (s + "\u4e2d" + u).substring(n + 1).equals(u) ? 1 : 0);
    if (n > 0) { h = mix(h, s.charAt(n - 1)); if (i % 9 == 8) return s.charAt(n); }
    return h + " " + s.replace(c, 'k').toUpperCase();
  }
  static Object arrays(int i) {
    int n = i % 70, at = i * 7 % 75; long h = 0;
    byte[] b = pattern(n, 1), b2 = b.clone(); char[] c = new char[n]; short[] s = new short[n]; int[] a = new int[n]; long[] j = new long[n]; boolean[] z = new boolean[n]; double[] d = new double[n];
    for (int k = 0; k < n; k++) { c[k] = (char) (k * 999); s[k] = (short) (k * 999); a[k] = -k * 99999; j[k] = k * 99999999999L; z[k] = k % 2 == 0; d[k] = k == 3 ? Double.NaN : -k; }
    char[] c2 = c.clone(); short[] s2 = s.clone(); int[] a2 = a.clone(); long[] j2 = j.clone(); boolean[] z2 = z.clone(); double[] d2 = d.clone();
    if (at < n) { b2[at]++; c2[at]--; s2[at] ^= 256; a2[at] += 1 << 20; j2[at] ^= 1L << 50; z2[at] = !z2[at]; d2[at] += 0.5; }
    h = mix(h, Arrays.equals(b, b2) ? 1 : 0); h = mix(h, Arrays.equals(c, c2) ? 1 : 0); h = mix(h, Arrays.equals(b, null) ? 1 : 0); h = mix(h, Arrays.equals((byte[]) null, null) ? 1 : 0); h = mix(h, Arrays.equals(a, a2) ? 1 : 0); h = mix(h, Arrays.equals(d, d2) ? 1 : 0);
    h = mix(h, Arrays.mismatch(b, b2)); h = mix(h, Arrays.mismatch(c, c2)); h = mix(h, Arrays.mismatch(s, s2)); h = mix(h, Arrays.mismatch(a, a2)); h = mix(h, Arrays.mismatch(j, j2)); h = mix(h, Arrays.mismatch(z, z2)); h = mix(h, Arrays.mismatch(d, d2));
    h = mix(h, Arrays.compare(b, b2)); h = mix(h, Arrays.compare(j, j2)); h = mix(h, Arrays.mismatch(b, n / 3, n, b2, 0, n / 2)); h = mix(h, Arrays.compareUnsigned(b, b2));
    h = mix(h, Arrays.hashCode(b2)); h = mix(h, Arrays.hashCode(c2)); h = mix(h, Arrays.hashCode(s2)); h = mix(h, Arrays.hashCode(a2)); h = mix(h, Arrays.hashCode(j2)); h = mix(h, Arrays.hashCode(Arrays.copyOf(a, n + 5))); h = mix(h, Arrays.hashCode(Arrays.copyOfRange(c, n / 3, n + 2)));
    return h;
  }

  // ---- allocation without a constructor, clones
  static class Plain implements Cloneable { int a = 5; long b = 6; Object c = "c"; static int made; Plain() { made++; } Plain copy() throws CloneNotSupportedException { return (Plain) clone(); } @Override public String toString() { return a + " " + b + c; } }
  static class NotCloneable { Object copy() throws CloneNotSupportedException { return clone(); } }
  static abstract class Abstract {}
  static class Late { static int x = garbage(1); int y = 7; }
  static Object instances(int i) throws Exception {
    Plain p = (Plain) U.allocateInstance(Plain.class);
    String r = p + "/"; p.a = i; p.b = i * 5L; p.c = "x" + i; Plain q = p.copy(); p.a = 0; r += q + "/" + (q != p) + (System.identityHashCode(p) != 0) + p.copy();
    int[] a = {i, 2, 3}, a2 = a.clone(); long[] j = {i}; Object[] o = {p, "o", null}, o2 = o.clone(); int[][] m = {{1}, {i}}; byte[] big = new byte[i * 100]; big[i * 99] = 9; byte[] none = new byte[0];
    a[0] = -1; o[0] = null; r += "" + a2[0] + a2.length + j.clone()[0] + (o2[0] == p) + o2.getClass().getSimpleName() + m.clone()[1][0] + big.clone()[i * 99] + big.clone().length + none.clone().length;
    synchronized (p) { System.identityHashCode(p); r += p.copy().a; }
    r += ((Late) U.allocateInstance(Late.class)).y + new ArrayList<>(List.of(1, i)).clone().toString() + new HashMap<>(Map.of(1, i)).clone();
    switch (i % 5) { case 0: return new NotCloneable().copy(); case 1: return U.allocateInstance(Abstract.class); case 2: a = null; return a.clone(); case 3: return U.allocateInstance(Runnable.class); default: return r; }
  }

  // ---- what wraps them: atomics, VarHandles, concurrent maps, under several threads
  static final VarHandle VH, INTS = MethodHandles.byteArrayViewVarHandle(int[].class, ByteOrder.BIG_ENDIAN), LONGS = MethodHandles.byteArrayViewVarHandle(long[].class, ByteOrder.LITTLE_ENDIAN);
  static { try { VH = MethodHandles.lookup().findVarHandle(Vol.class, "i", int.class); } catch (ReflectiveOperationException e) { throw new Error(e); } }
  static Object handles(int i) {
    Vol v = new Vol(); byte[] b = pattern(24, i);
    VH.set(v, i); VH.setVolatile(v, (int) VH.getVolatile(v) + 1);
    String r = "" + VH.compareAndSet(v, i, 3) + VH.compareAndSet(v, i + 1, 4) + (int) VH.getAndAdd(v, i) + (int) VH.getAndSet(v, 9) + (int) VH.get(v) + (int) INTS.get(b, i % 20) + (long) LONGS.get(b, i % 16);
    INTS.set(b, i % 20, i); LONGS.set(b, i % 16, ~(long) i); r += Arrays.hashCode(b);
    if (i % 3 == 0) return r + (int) INTS.getVolatile(b, i % 20);
    return r;
  }
  static Object atomics(int i) throws Exception {
    AtomicInteger a = new AtomicInteger(i); AtomicLong l = new AtomicLong(i); AtomicBoolean z = new AtomicBoolean(); AtomicReference<String> s = new AtomicReference<>("a"); AtomicIntegerArray arr = new AtomicIntegerArray(5); LongAdder adder = new LongAdder();
    ConcurrentHashMap<Integer, Integer> m = new ConcurrentHashMap<>(); ConcurrentLinkedQueue<Integer> q = new ConcurrentLinkedQueue<>();
    Runnable work = () -> { for (int k = 0; k < 60; k++) { a.incrementAndGet(); l.addAndGet(k); arr.getAndAdd(k % 5, 2); adder.increment(); m.merge(k % 7, 1, Integer::sum); q.add(k); a.updateAndGet(x -> x + 1); } };
    if (i % 25 == 0) { Thread[] ts = new Thread[4]; for (int k = 0; k < 4; k++) (ts[k] = new Thread(work)).start(); for (Thread t : ts) t.join(); } else work.run();
    int sum = 0; for (int x : q) sum += x;
    return a + " " + l + z.compareAndSet(false, true) + z.getAndSet(false) + s.compareAndSet("b", "c") + s.getAndSet("d") + s + arr + adder + new TreeMap<>(m) + sum + a.compareAndSet(a.get(), 1) + a.getAndDecrement() + a;
  }

  // ---- small callees that write: in place only when nothing after a write may need the real call, which would write again
  static int counted, countedMore; static Object kept;
  static class Pen {
    int n; long w; Object ref; Pen next; int[] a = new int[4]; final int[] log = new int[3];
    Pen() {} Pen(int n, Object ref) { this.n = n; this.ref = ref; w = n * 3L; }
    void set(int v) { n = v; } Pen with(Object o) { ref = o; return this; } int post() { return n++; } void both(int v, long l) { n = v; w = l; ref = null; }
    void other(Pen p, int v) { n++; p.n = v; }                        // null after a write
    void element(int k, int v) { counted++; a[k] = v; }               // a bound after a write
    void divide(int k) { countedMore++; n = 100 / k; }                // a division after a write
    void branch(int k) { if (k > 3) { n += k; } else { w += k; } counted++; }
    void swap(int i, int j) { int t = a[i]; a[i] = a[j]; a[j] = t; }  // the second store's index was checked, but only by luck
    void nested(int v) { set(v); post(); next.set(v); }               // a call on what may be null after a write
    void late(int v) { if (v % 2 == 0) { n = v; return; } a[v % 5] = v; }
    void store(Object[] to, Object v) { counted++; to[0] = v; }       // ArrayStoreException after a write
  }
  static class Quill extends Pen { int own; Quill(int n) { super(n, "q"); own = n + 1; } @Override void set(int v) { super.set(v); own++; } }
  static Object writers(int i) {
    Pen p = i % 3 == 0 ? new Quill(i) : new Pen(i, "r" + i), q = i % 7 == 6 ? null : new Pen();
    String r = "";
    counted = countedMore = 0;
    p.set(i); p.with("w" + i).post(); r += p.n + " " + p.w + p.ref; p.both(i * 3, i * 5L); r += p.n + " " + p.w + p.ref; p.next = q;
    try { p.other(q, i); } catch (NullPointerException e) { r += where(e); } r += p.n;
    try { p.element(i % 5, i); } catch (ArrayIndexOutOfBoundsException e) { r += e.getMessage() + where(e); } r += counted;
    try { p.divide(i % 4); } catch (ArithmeticException e) { r += e.getMessage() + where(e); } r += p.n + " " + countedMore;
    p.branch(i % 8); r += p.n + " " + p.w + counted;
    try { p.swap(i % 4, (i + 1) % 5); } catch (ArrayIndexOutOfBoundsException e) { r += e.getMessage() + where(e); } r += Arrays.toString(p.a);
    try { p.nested(i); } catch (NullPointerException e) { r += where(e); } r += p.n;
    try { p.late(i); } catch (ArrayIndexOutOfBoundsException e) { r += where(e); } r += p.n + Arrays.toString(p.a);
    try { p.store(i % 2 == 0 ? new String[1] : new Integer[1], "v"); } catch (ArrayStoreException e) { r += where(e); }  // (Zero's has no message)
    r += counted;
    kept = p; if (p instanceof Quill u) r += u.own; Pen none = i % 5 == 4 ? null : p; none.set(3);
    return r + ((Pen) kept).n;
  }

  // ---- small callees with handlers
  static int caught, finals;
  static int tried(int[] a, int k) { try { return a[k]; } catch (ArrayIndexOutOfBoundsException e) { caught++; return -k; } }
  static int atLast(Pen p) { try { return p.n; } finally { finals++; } }
  static int rethrown(Object o) { try { return ((String) o).length(); } catch (ClassCastException e) { throw new IllegalStateException(where(e)); } }
  static Object guarded(int i) {
    int[] a = {i, 5, 6}; Pen p = i % 9 == 8 ? null : new Pen(i, null); String r = ""; caught = finals = 0;
    r += tried(a, i % 5) + " " + tried(a, 1) + caught;
    try { r += atLast(p); } catch (NullPointerException e) { r += where(e); } r += finals;
    try { r += rethrown(i % 6 == 5 ? (Object) i : "abc"); r += rethrown(null); } catch (RuntimeException e) { r += e + where(e); }
    ByteBuffer b = ByteBuffer.allocateDirect(8); b.putInt(0, i); r += b.getInt(0) + b.get(3) + b.getShort(2);
    if (i % 7 == 6) return r + b.get(8);
    return r;
  }

  // ---- a recursion that writes, tried in its own code and given up at every depth: what it leaves must not make
  // the frame bigger, or V8's stack ends before Zero's and the JVM with it
  static int deepest;
  static long down(long a, long b, double c, double e, int n, int stop) { deepest = n; return n == stop ? a : 1 + down(b, a + 1, e, c * 2, n + 1, stop); }
  static Object overflow(int i) {
    if (i % 40 != 39) return down(i, 2, 3, 4, 0, 30);
    try { return down(0, 1, 2, 3, 0, -1); } catch (StackOverflowError e) { return deepest > 200; }
  }

  public static void main(String[] args) throws Exception {
    run("unsafe", i -> unsafe(i));
    run("ordered", i -> ordered(i));
    run("noUnsafe", i -> noUnsafe(i % 12 < 6 ? U : null, i));
    run("cards", i -> cards(i));
    run("volatiles", i -> volatiles(i));
    run("threads", i -> threads(i));
    run("hashes", i -> hashes(i));
    run("classes", i -> classes(i));
    run("references", i -> references(i));
    run("indices", i -> indices(i));
    run("doubles", i -> doubles(i));
    run("fdlibm", i -> fdlibm(i));
    run("checksums", i -> checksums(i));
    run("clocks", i -> clocks(i));
    run("numbers", i -> numbers(i));
    run("copies", i -> copies(i));
    run("wrongCopies", i -> wrongCopies(i));
    run("strings", i -> strings(i));
    run("arrays", i -> arrays(i));
    run("instances", i -> instances(i));
    run("handles", i -> handles(i));
    run("atomics", i -> atomics(i));
    run("writers", i -> writers(i));
    run("guarded", i -> guarded(i));
    run("overflow", i -> overflow(i));
  }
}
