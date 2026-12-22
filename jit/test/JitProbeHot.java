import java.lang.invoke.*;
import java.util.*;
import java.util.function.*;

/**
 * What the JIT compiles in place once the VM has resolved it (jit_module.h's WjitInline): every case runs
 * ROUNDS times, so it is interpreted, resolved, compiled and then compiled code (-Djit.threshold=20), and
 * its answers over all rounds are folded into one line. jit/test/jvm.sh compares them with the host JVM's.
 */
public class JitProbeHot {
  static final int ROUNDS = 400;
  interface Case { Object at(int i) throws Throwable; }
  static void run(String name, Case c) {
    long h = 7;
    for (int i = 0; i < ROUNDS; i++) {
      Object v;
      try { v = c.at(i); } catch (Throwable t) { v = t.getClass().getName() + ": " + t.getMessage(); }
      h = h * 31 + String.valueOf(v).hashCode();
      if (i == ROUNDS - 1) System.out.println(name + " " + h + " last " + v);
    }
  }

  // Static fields, each type.
  static boolean z; static byte b; static char c; static short s; static int i4; static long j; static float f; static double d;
  static Object o; static String str; static int[] arr; static volatile int vol; static volatile Object volO;
  static Object statics(int i) {
    z = (i & 1) != 0; b = (byte) (i * 7); c = (char) (i * 901); s = (short) (i * 701); i4 = i * 123456789; j = i * 1234567890123L;
    f = i / 3f; d = i / 7d; str = "s" + i; o = new int[] {i}; arr = (int[]) o; vol = i; volO = str;
    return z + " " + b + " " + (int) c + " " + s + " " + i4 + " " + j + " " + f + " " + d + " " + str + " " + arr[0] + " " + vol + " " + volO;
  }

  // Classes and interfaces: casts and instanceof, hits, misses and null.
  interface I0 {} interface I1 extends I0 {} interface I2 {}
  static class A implements I1 {
    private int x; String name; boolean flag; byte small; long wide; double real; Object ref;
    A(int x) { this.x = x; name = "a" + x; flag = (x & 1) != 0; small = (byte) x; wide = x * 10000000019L; real = x / 9d; ref = this; }
    int getX() { return x; } String getName() { return name; } boolean isFlag() { return flag; } byte getSmall() { return small; }
    long getWide() { return wide; } double getReal() { return real; } Object getRef() { return ref; }
    final int finalX() { return x; }
    int virt(int k) { return x + k; }
    static int twice(int k) { return 2 * k; }
  }
  static class B extends A implements I2 { B(int x) { super(x); } @Override int getX() { return -super.getX(); } @Override int virt(int k) { return super.virt(k) * 3; } }
  static final class C extends B { C(int x) { super(x); } @Override String getName() { return null; } }
  static class D {}
  static Object make(int i) {
    switch (i % 8) {
      case 0: return new A(i); case 1: return new B(i); case 2: return new C(i); case 3: return new D(); case 4: return null;
      case 5: return new B[] {new C(i)}; case 6: return new int[i]; default: return "x" + i;
    }
  }
  static String is(Object v) {
    return "" + (v instanceof A) + (v instanceof B) + (v instanceof C) + (v instanceof I0) + (v instanceof I1) + (v instanceof I2) + (v instanceof Object)
        + (v instanceof A[]) + (v instanceof Object[]) + (v instanceof I2[]) + (v instanceof int[]) + (v instanceof CharSequence) + (v instanceof Cloneable);
  }
  static int cast(Object v, int how) {
    switch (how % 6) {
      case 0: return ((A) v) == null ? 0 : 1; case 1: return ((B) v) == null ? 0 : 2; case 2: return ((I0) v) == null ? 0 : 3;
      case 3: return ((I2) v) == null ? 0 : 4; case 4: return ((A[]) v) == null ? 0 : 5; default: return ((CharSequence) v) == null ? 0 : 6;
    }
  }

  // Calls: getters (one overridden, one on null), virtual, special, static, what they throw and where.
  static String getters(A a) { return a.getX() + a.getName() + a.isFlag() + a.getSmall() + a.getWide() + a.getReal() + (a.getRef() == a) + a.finalX(); }
  static int calls(A a, int i) { return a.virt(i) + A.twice(i) + a.virt(A.twice(i)); }
  static String where(A a, int i) {
    try { return "" + calls(a, i) + a.getX(); }
    catch (NullPointerException e) { StackTraceElement t = e.getStackTrace()[0]; return t.getMethodName() + ":" + t.getLineNumber() + " " + e.getMessage(); }
  }
  static int deep(int n) { return n == 0 ? 0 : 1 + deep(n - 1); }
  static long mixed(int a, long b, float c, double d, Object e, long f) { return a + b * 3 + (long) c + (long) d + (e == null ? 0 : e.hashCode()) + f; }
  static int thrower(int i) { if (i % 3 == 0) throw new IllegalStateException("t" + i); return i; }
  static int catcher(int i) { int k = i * 2; try { k += thrower(i); } catch (IllegalStateException e) { k -= e.getMessage().length(); } return k; }
  static synchronized int locked(int i) { return i + 1; }

  // Constants.
  static Object constants(int i) { Object v = i % 2 == 0 ? "literal" : JitProbeHot.class; return v == "literal" ? "same" : ((Class<?>) v).getName() + String.class + int[].class; }

  // Allocation under pressure: objects of several sizes, some kept, so collections move them while compiled code runs.
  static class Big { long a, b, c, d, e, f; Object g; Big(int i) { f = i; g = "g" + i; } }
  static class Huge { long a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, b0, b1, b2, b3, b4, b5, b6, b7, b8, b9; }
  static class Node { Node next; Object v; int n; Node(Node next, Object v, int n) { this.next = next; this.v = v; this.n = n; } }
  static Node kept;
  static Object allocate(int i) {
    Node head = null;
    for (int k = 0; k < 300; k++) { head = new Node(head, new Big(k), k); new Huge().b9 = k; }
    if (i % 20 == 0) kept = new Node(i % 100 == 0 ? null : kept, head, i);
    if (i % 100 == 99) System.gc();
    long sum = 0;
    for (Node n = head; n != null; n = n.next) { Big big = (Big) n.v; sum += n.n + big.f + big.a + ((String) big.g).length(); }
    for (Node n = kept; n != null; n = n.next) for (Node m = (Node) n.v; m != null; m = m.next) sum += ((Big) m.v).f;
    return sum;
  }
  // Old objects pointing at new ones: without their card marks a young collection would lose these.
  static Object[] table = new Object[64]; static Node old = new Node(null, null, 0); static Object root;
  static Object cards(int i) {
    table[i % 64] = new Big(i); old.v = new Big(i + 1); root = new Big(i + 2);
    for (int k = 0; k < 2000; k++) new Big(k);
    long sum = ((Big) old.v).f + ((Big) root).f;
    for (Object t : table) if (t != null) sum += ((Big) t).f + ((Big) t).g.hashCode();
    return sum;
  }
  static Object stores(int i) {
    Object[] to = i % 3 == 0 ? new A[4] : i % 3 == 1 ? new Object[4] : new I2[4];
    // The exception without its message: Zero's interpreter gives none, HotSpot's names the class.
    try { to[i % 5] = i % 4 == 0 ? null : i % 4 == 1 ? new A(i) : i % 4 == 2 ? new B(i) : "s"; }
    catch (ArrayStoreException e) { return "ArrayStoreException"; }
    return to[i % 5] == null ? "null" : to[i % 5].getClass().getSimpleName();
  }
  static Object nullStore(int i) { Object[] a = null; a[i] = "x"; return a; }
  static int finalized;
  static class Fin { int x; Fin(int x) { this.x = x; } @SuppressWarnings("removal") protected void finalize() { finalized++; } }
  static Object finalizers(int i) throws Exception {
    int x = new Fin(i).x;
    if (i != ROUNDS - 1) return x;
    for (int k = 0; k < 100 && finalized == 0; k++) { System.gc(); Thread.sleep(20); }
    return finalized > 0;
  }

  // Bits, getClass, method handles and lambdas.
  static Object bits(int i) {
    float nan = Float.intBitsToFloat(0x7fc00000 | i); int r = Float.floatToRawIntBits(i * 1.1f);
    return r + " " + Float.isNaN(nan) + " " + Float.intBitsToFloat(r + i) + " " + Double.doubleToRawLongBits(i / 3d) + " " + Double.longBitsToDouble(0x3ff0000000000000L + i);
  }
  static Object classOf(Object v) { return v.getClass(); }
  static final MethodHandle VIRT, STATIC, SPECIAL, IFACE, BOUND;
  static {
    try {
      MethodHandles.Lookup l = MethodHandles.lookup();
      VIRT = l.findVirtual(A.class, "virt", MethodType.methodType(int.class, int.class));
      STATIC = l.findStatic(JitProbeHot.class, "mixed", MethodType.methodType(long.class, int.class, long.class, float.class, double.class, Object.class, long.class));
      SPECIAL = l.findConstructor(B.class, MethodType.methodType(void.class, int.class));
      IFACE = l.findVirtual(CharSequence.class, "length", MethodType.methodType(int.class));
      BOUND = MethodHandles.guardWithTest(l.findVirtual(Object.class, "equals", MethodType.methodType(boolean.class, Object.class)).bindTo("yes"),
          MethodHandles.dropArguments(MethodHandles.constant(String.class, "guarded"), 0, Object.class),
          l.findStatic(String.class, "valueOf", MethodType.methodType(String.class, Object.class)));
    } catch (ReflectiveOperationException e) { throw new Error(e); }
  }
  static Object handles(int i) throws Throwable {
    A a = i % 7 == 6 ? null : i % 2 == 0 ? new A(i) : new B(i);
    long r = (long) STATIC.invokeExact(i, (long) i << 33, i / 2f, i / 5d, (Object) "e", -1L);
    B made = (B) SPECIAL.invokeExact(i);
    r += (int) IFACE.invokeExact((CharSequence) ("abc" + i)) + made.getX();
    String g = (String) BOUND.invokeExact((Object) (i % 2 == 0 ? "yes" : "no"));
    return r + g + (int) VIRT.invokeExact(a, i);
  }
  static Object lambdas(int i) {
    int k = i * 3; IntUnaryOperator add = x -> x + k; Supplier<String> sup = () -> "v" + k; Function<Object, String> ref = String::valueOf;
    return add.applyAsInt(i) + sup.get() + ref.apply(i % 5 == 0 ? null : i) + locked(i);
  }
  static int initialized;
  static class Late { static int v = ++initialized; static int get() { return v; } }
  static Object late(int i) { return i < 10 ? initialized : Late.get() + Late.v; }

  // Small callees in their caller's code (bytecode_jit.hpp): each type in and out, branches, calls in calls,
  // and every way to leave them: null, bounds, / by zero, a throw, a failed cast, an override, code not run yet.
  static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
  static boolean odd(int i) { return (i & 1) != 0; }
  static byte toB(int i) { return (byte) (i * 37); } static char toC(int i) { return (char) (i * 7919); } static short toS(int i) { return (short) (i * 7919); }
  static long sumJ(int a, long b, int c) { return a + b * c; } static float halfF(float x, long y) { return x / 2 + y; } static double mixD(double a, float b, int c) { return a * b - c; }
  static float nanMax(float a, float b) { return a > b ? a : b; } static double nanMin(double a, double b) { return a < b ? a : b; }
  static Object pick(Object a, Object b, int i) { return odd(i) ? a : b; }
  static int swap(int a, int b) { int t = a; a = b; b = t; a += 3; return a * 1000 + b; }
  static int which(int i) { switch (i % 5) { case 0: return 10; case 1: return 11; case 3: return 13; default: return -1; } }
  static int nest1(int i) { return nest2(i + 1) + nest2(i + 2); } static int nest2(int i) { return nest3(i) * 2 + nest3(i + 5); } static int nest3(int i) { return clamp(i, 10, 300) + which(i); }
  static int selfish(int n) { return n <= 0 ? 0 : 1 + selfish(n - 1); }
  static Object small(int i) {
    return clamp(i, 50, 350) + " " + odd(i) + " " + toB(i) + " " + (int) toC(i) + " " + toS(i) + " " + sumJ(i, 1L << 40, -i) + " " + halfF(i, 1L << 30) + " " + mixD(i / 3d, i / 7f, i)
        + " " + nanMax(i, i % 3 == 0 ? Float.NaN : 9f) + " " + nanMin(i % 3 == 1 ? Double.NaN : i, 70.5) + " " + pick("a" + i, null, i) + " " + swap(i, 2 * i) + " " + which(i) + " " + nest1(i) + " " + selfish(i % 9);
  }
  static int[] ints = {3, 1, 4, 1, 5, 9, 2, 6}; static byte[] bytes = {1, -2, 3}; static Object[] objs = {"x", null, 7}; static long[] longs = {1L << 50, -1};
  static int at(int[] a, int i) { return a[i]; } static int atB(byte[] a, int i) { return a[i] & 0xff; } static Object atO(Object[] a, int i) { return a[i]; } static long atL(long[] a, int i) { return a[i]; }
  static int through(int[] a, int i) { return at(a, i) + a.length; }
  static int over(int a, int b) { return a / b + a % b; } static long overJ(long a, long b) { return a / b - a % b; }
  static int checked(int i, int n) { if (i < 0 || i >= n) throw new IndexOutOfBoundsException("at " + i + " of " + n); return i; }
  static int checkedTwice(int i, int n) { return checked(i, n) + checked(i + 1, n + 1); }
  static A asA(Object v) { return (A) v; } static String asS(Object v) { return (String) v; } static boolean isC(Object v) { return v instanceof C; }
  static int size(CharSequence s) { return s == null ? -1 : s.length(); }
  static int volatileRead() { return vol; } static int count; static int bump() { return ++count; }
  static String trace(Throwable t) {
    // Zero's interpreter says "/ by long zero" for a long, HotSpot's "/ by zero".
    StringBuilder s = new StringBuilder(t.getClass().getSimpleName() + ": " + (t instanceof ArithmeticException ? "" : t.getMessage()));
    for (StackTraceElement e : t.getStackTrace()) { if (!e.getClassName().startsWith("JitProbeHot") || e.getMethodName().equals("run")) break; s.append(' ').append(e.getMethodName().startsWith("lambda") ? "lambda" : e.getMethodName()).append(':').append(e.getLineNumber()); }
    return s.toString();
  }
  static Object leaves(int i) {
    int k = i / 12, n = -5;
    try {
      switch (i % 12) {
        case 0: n = at(k % 5 == 4 ? null : ints, k % 10 - 1); break;
        case 1: n = atB(bytes, k % 4); break;
        case 2: return atO(k % 7 == 6 ? null : objs, k % 4);
        case 3: n = (int) (atL(longs, k % 3) >> 40); break;
        case 4: n = through(ints, k % 9); break;
        case 5: n = over(k % 6 == 5 ? Integer.MIN_VALUE : k, k % 6 - 4); break;
        case 6: n = (int) overJ(k % 6 == 5 ? Long.MIN_VALUE : k, k % 6 - 4); break;
        case 7: n = checkedTwice(k % 6 - 1, 4); break;
        case 8: n = asA(make(k)) == null ? 0 : 1; break;
        case 9: n = size(asS(k % 3 == 0 ? null : k % 3 == 1 ? "str" : (Object) k)); break;
        case 10: n = (isC(make(k)) ? 1 : 0) + volatileRead() * 0 + bump(); break;
        default: n = asA(k % 4 == 3 ? null : make(k % 3)).virt(at(ints, k % 8)); break;
      }
    } catch (RuntimeException e) { return trace(e); }
    return n;
  }
  // The same calls without a handler around them, from a method whose own state must survive the real call.
  static long around(int i) {
    long j1 = i * 3L; float f1 = i / 4f; String s1 = "k" + i; int sum = 0;
    for (int k = 0; k < 6; k++) { sum += through(ints, k) + checked(k, 6) + (int) (j1 >> k) + size(k == 3 ? null : s1); f1 += halfF(k, j1); }
    return sum + (long) f1 + through(ints, i % 50 == 49 ? 8 : 0) + s1.length();
  }
  // The library's own: strings (both encodings), lists, maps, boxes.
  static Object library(int i) {
    String s = i % 2 == 0 ? "latin-" + i : "\u0416\u4e2d-" + i; StringBuilder b = new StringBuilder(); List<Object> l = new ArrayList<>(); Map<Object, Object> m = new HashMap<>();
    for (int k = 0; k < s.length(); k++) { char ch = s.charAt(k); b.append(ch); l.add(ch); m.merge(ch, 1, (x, y) -> (Integer) x + (Integer) y); }
    Object last;
    try { last = i % 3 == 0 ? s.charAt(s.length()) : i % 3 == 1 ? l.get(-1) : Objects.requireNonNull(i % 4 == 0 ? null : s, "none"); } catch (RuntimeException e) { last = e; }
    return b.reverse() + " " + l.size() + l.get(i % l.size()) + m.hashCode() + s.equals("latin-" + i) + Integer.compare(i, 200) + Objects.equals(s, l) + Math.max(i, 100) + last;
  }

  public static void main(String[] args) throws Exception {
    run("statics", i -> statics(i));
    run("instanceof", i -> is(make(i)));
    run("checkcast", i -> cast(make(i), i / 8));
    run("getters", i -> getters(i % 9 == 8 ? null : i % 3 == 0 ? new A(i) : i % 3 == 1 ? new B(i) : new C(i)));
    run("calls", i -> calls(i % 2 == 0 ? new A(i) : new C(i), i));
    run("where", i -> where(i % 4 == 3 ? null : new B(i), i));
    run("deep", i -> deep(i));
    run("mixed", i -> mixed(i, i * 5L, i / 2f, i / 4d, i % 2 == 0 ? null : "h", -i));
    run("catcher", i -> catcher(i));
    run("constants", i -> constants(i));
    run("allocate", i -> allocate(i));
    run("cards", i -> cards(i));
    run("stores", i -> stores(i));
    run("nullStore", i -> nullStore(i));
    run("finalizers", i -> finalizers(i));
    run("bits", i -> bits(i));
    run("classOf", i -> classOf(i % 6 == 5 ? null : i % 2 == 0 ? "s" : new int[0]));
    run("handles", i -> handles(i));
    run("lambdas", i -> lambdas(i));
    run("late", i -> late(i));
    run("small", i -> small(i));
    run("leaves", i -> leaves(i));
    run("around", i -> around(i));
    run("library", i -> library(i));
  }
}
