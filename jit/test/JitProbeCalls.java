import java.lang.classfile.ClassFile;
import java.lang.constant.*;
import java.lang.invoke.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.function.*;

/**
 * Calls between compiled methods (bytecode_jit.hpp, CALLS): every kind of call with every type in and out,
 * and what may go wrong in one: a null receiver, a class that does not implement the interface, a class whose
 * initialisation fails, a throw through many frames, a stack overflow, a collection while the frames
 * are there, classes unloaded, several threads. As JitProbeHot, whose harness this is: each case runs ROUNDS times,
 * interpreted, then compiled, and jit/test/jvm.sh compares the answers with the host JVM's.
 */
public class JitProbeCalls {
  static final int ROUNDS = 400;
  interface Case { Object at(int i) throws Throwable; }
  static void run(String name, Case c) {
    long h = 7;
    for (int i = 0; i < ROUNDS; i++) {
      Object v;
      try { v = c.at(i); } catch (Throwable t) { v = trace(t); }
      h = h * 31 + String.valueOf(v).hashCode();
      if (i == ROUNDS - 1) System.out.println(name + " " + h + " last " + v);
    }
  }
  /** The exception and where it was thrown, down to run: methods and lines, as compiled frames must give them. */
  static String trace(Throwable t) {
    StringBuilder s = new StringBuilder(t.getClass().getSimpleName());
    // Zero's messages are not always HotSpot's; ours, thrown by the probe, are.
    if (t instanceof IllegalStateException) s.append(": ").append(t.getMessage());
    for (StackTraceElement e : t.getStackTrace()) {
      if (e.getClassName().equals("JitProbeCalls") && e.getMethodName().equals("run")) break;
      if (!e.getClassName().startsWith("JitProbeCalls") && !e.getClassName().startsWith("Made")) { s.append(" -"); continue; }
      s.append(' ').append(e.getMethodName().startsWith("lambda") ? "lambda" : e.getMethodName()).append(':').append(e.getLineNumber());
    }
    return s.toString();
  }

  // Too big, or too odd, to be compiled in their caller: the call is a real one.
  static int sink;
  static int fib(int n) { sink++; return n < 2 ? n : fib(n - 1) + fib(n - 2); }
  static long fibJ(long n) { sink++; return n < 2 ? n : fibJ(n - 1) + fibJ(n - 2); }
  static double fibD(double n) { sink++; return n < 2 ? n : fibD(n - 1) + fibD(n - 2); }
  static float fibF(float n) { sink++; return n < 2 ? n : fibF(n - 1) + fibF(n - 2); }
  static String fibS(int n) { sink++; return n < 2 ? "" + n : fibS(n - 1).length() + fibS(n - 2); }
  static boolean rZ(int i) { sink = i; return (i & 5) != 0; }
  static byte rB(int i) { sink = i; return (byte) (i * 77); }
  static char rC(int i) { sink = i; return (char) (i * 7777); }
  static short rS(int i) { sink = i; return (short) (i * 7777); }
  static void rV(int i) { sink += i; }
  static long all(boolean z, byte b, char c, short s, int i, long j, float f, double d, Object o, long k, Object p, int last) {
    sink++;
    return (z ? 1 : 0) + b * 3L + c * 5L + s * 7L + i * 11L + j * 13 + (long) (f * 17) + (long) (d * 19) + (o == null ? 0 : o.hashCode()) + k * 23 + (p == null ? 0 : p.hashCode()) + last * 29L;
  }
  static Object types(int i) {
    rV(i);
    return fib(i % 12) + " " + fibJ(i % 9) + " " + fibD(i % 8) + " " + fibF(i % 7) + " " + fibS(i % 6) + " " + rZ(i) + rB(i) + (int) rC(i) + " " + rS(i) + " "
        + all(rZ(i), rB(i), rC(i), rS(i), i, i * 5L, i / 4f, i / 8d, i % 3 == 0 ? null : "o" + i, -i, "p", i);
  }

  // Interfaces: one implementation or many, defaults, private and static ones, Object's methods, inheritance.
  interface Shape { int area(int k); long wide(long a, double b); Object self(Object o); default int twice(int k) { sink++; return 2 * area(k) + hidden(k); } private int hidden(int k) { sink++; return k + area(1); } static int st(int k) { sink++; return k * 3; } }
  interface Named extends Shape { String name(); default Object self(Object o) { sink++; return name() + o; } }
  static class S0 implements Shape { int v; S0(int v) { this.v = v; } public int area(int k) { sink++; return v * k; } public long wide(long a, double b) { sink++; return a * v + (long) b; } public Object self(Object o) { sink++; return o; } @Override public String toString() { sink++; return "S" + v; } @Override public int hashCode() { sink++; return v; } @Override public boolean equals(Object o) { sink++; return o instanceof S0 s && s.v == v; } }
  static class S1 extends S0 { S1(int v) { super(v); } public int area(int k) { sink++; return super.area(k) + 1; } }
  static class S2 extends S1 implements Named { S2(int v) { super(v); } public String name() { sink++; return "two" + v; } public Object self(Object o) { sink++; return Named.super.self(o); } }
  record S3(int v) implements Named { public int area(int k) { sink++; return v - k; } public long wide(long a, double b) { sink++; return a - (long) b; } public String name() { sink++; return "three"; } }
  enum S4 implements Shape { A, B { public int area(int k) { sink++; return -k; } }; public int area(int k) { sink++; return ordinal() + k; } public long wide(long a, double b) { sink++; return a; } public Object self(Object o) { sink++; return name(); } }
  static Shape shape(int i) {
    switch (i % 8) { case 0: return new S0(i); case 1: return new S1(i); case 2: return new S2(i); case 3: return new S3(i); case 4: return S4.A; case 5: return S4.B;
      case 6: return new Shape() { public int area(int k) { sink++; return i ^ k; } public long wide(long a, double b) { sink++; return a ^ i; } public Object self(Object o) { sink++; return this == o; } };
      default: return null; }
  }
  static String use(Shape s, int i) { return s.area(i) + " " + s.wide(i, i / 2d) + " " + s.self("x" + i) + " " + s.twice(i) + " " + Shape.st(i); }
  static String objectOf(Shape s, int i) { boolean same = s.equals(s); return s.getClass().isInterface() + " " + same + (i % 8 < 4 ? s.hashCode() + s.toString() : ""); }
  static Object one(int i) { return use(new S0(i), i); }
  static Object many(int i) { return use(shape(i % 7), i); }
  static Object nulls(int i) { return i % 2 == 0 ? use(shape(i), i) : objectOf(shape(i), i); }
  static Object lists(int i) {
    List<Object> l = i % 3 == 0 ? new ArrayList<>() : i % 3 == 1 ? new LinkedList<>() : new Vector<>();
    for (int k = 0; k < 20; k++) l.add(k * i);
    Collections.reverse(l);
    int s = 0;
    for (Object o : l) s = s * 31 + o.hashCode();
    Map<Object, Object> m = i % 2 == 0 ? new TreeMap<>() : new LinkedHashMap<>();
    for (Object o : l) m.put(o, o);
    return s + " " + m.size() + l.subList(2, 5);
  }

  // Null receivers, private and special calls, and a throw through frames of several kinds.
  static final class V { int n; V(int n) { this.n = n; } private int priv(int k) { sink++; return n + k; } int virt(int k) { sink++; return n * k; } }
  static int onNull(V v, int i) { return i % 2 == 0 ? v.priv(i) : v.virt(i); }
  static Object nullCalls(int i) { return onNull(i % 5 == 4 ? null : new V(i), i); }
  static int down(int n, Shape s) { sink++; if (n == 0) throw new IllegalStateException("bottom " + s.area(3)); return n % 3 == 0 ? downI(n - 1, s) : n % 3 == 1 ? down(n - 1, s) + 1 : downL((long) n - 1, s, 2.5); }
  static int downI(int n, Shape s) { sink++; return down(n, s) * 2; }
  static int downL(long n, Shape s, double d) { sink++; Object keep = "k" + n; int r = down((int) n, s); return r + keep.hashCode() + (int) d; }
  static Object thrown(int i) { return down(i % 23, new S0(i)); }
  static int caught(int n, Shape s) { sink++; try { return down(n, s); } catch (IllegalStateException e) { return trace(e).length() + n; } finally { sink++; } }
  static Object caughtInside(int i) { int before = i * 7; String s = "s" + i; int r = caught(i % 11, new S1(i)); return r + before + s; }
  static int rethrow(int n) { sink++; try { return n == 0 ? Integer.parseInt("x") : rethrow(n - 1); } catch (NumberFormatException e) { if (n % 4 == 3) throw new IllegalStateException("at " + n, e); throw e; } }
  static Object rethrown(int i) { return rethrow(i % 9); }

  // The stack overflows: caught where it began, and in the middle; then everything still works.
  static int depth;
  static int forever(int n, long a, Object o) { depth++; return forever(n + 1, a * 3, o) + 1; }
  static int half(int n) { depth++; try { return half(n + 1) + 1; } catch (StackOverflowError e) { return n > 200 ? 0 : -1; } }
  static Object overflow(int i) {
    if (i % 40 != 39) return fib(5);
    depth = 0;
    String how = "none";
    try { forever(0, i, "o"); } catch (StackOverflowError e) { how = e.getStackTrace().length + " " + e.getStackTrace()[5].getMethodName(); }
    boolean deep = depth > 1000;
    int h = half(0);
    return how + deep + (h > 100) + fib(10) + use(shape(i % 7), i);
  }

  // Collections with many compiled frames, each holding objects only it knows.
  static Object[] pile(int n, Object[] mine) {
    Object[] own = {mine, "own" + n, new int[n]}; String s = new String("s" + n);
    if (n % 25 == 0) { System.gc(); for (int k = 0; k < 200; k++) sink += new int[100].length; }
    Object[] below = n == 0 ? own : pile(n - 1, own);
    if (own[0] != mine || !own[1].equals("own" + n) || ((int[]) own[2]).length != n || !s.equals("s" + n)) throw new IllegalStateException("lost at " + n);
    return n % 2 == 0 ? own : below;
  }
  static Object collected(int i) { return i % 10 != 9 ? pile(3, null).length : pile(60 + i % 7, new Object[] {i}).length; }

  // Classes that fail to initialise, or are not yet.
  static class Bad { static int v = fail(); static int fail() { throw new IllegalStateException("clinit"); } static int get(int k) { sink++; return v + k; } }
  static Object bad(int i) { try { return Bad.get(i); } catch (ExceptionInInitializerError e) { return "EIIE " + e.getCause().getMessage(); } catch (NoClassDefFoundError e) { return "NCDFE"; } }
  static int inits;
  static class Late { static { inits++; } static int get(int k) { sink++; return k + inits; } }
  static Object late(int i) { return i < 100 ? inits : Late.get(i); }

  // Classes made here: one that calls the interface on anything; one that says it implements it and does not.
  static MethodHandle anyArea; static Shape partial;
  static class Made0 extends ClassLoader { Made0() { super(JitProbeCalls.class.getClassLoader()); } Class<?> of(String n, byte[] b) { return defineClass(n, b, 0, b.length); } }
  static void make() throws Exception {
    ClassDesc shape = Shape.class.describeConstable().get(), object = ConstantDescs.CD_Object;
    MethodTypeDesc area = MethodTypeDesc.of(ConstantDescs.CD_int, ConstantDescs.CD_int);
    // Its own interface and implementation: another loader's could not see this one's package-private Shape.
    ClassDesc i = ClassDesc.of("MadeI"), c = ClassDesc.of("MadeCaller"), p = ClassDesc.of("MadePartial");
    Made0 l = new Made0();
    int pub = ClassFile.ACC_PUBLIC;
    l.of("MadeI", ClassFile.of().build(i, b -> b.withFlags(pub | ClassFile.ACC_INTERFACE | ClassFile.ACC_ABSTRACT).withMethod("area", area, pub | ClassFile.ACC_ABSTRACT, m -> {})));
    Class<?> caller = l.of("MadeCaller", ClassFile.of().build(c, b -> b.withFlags(pub).withMethodBody("call", MethodTypeDesc.of(ConstantDescs.CD_int, object, ConstantDescs.CD_int), pub | ClassFile.ACC_STATIC,
        x -> x.aload(0).iload(1).invokeinterface(i, "area", area).ireturn())));
    Class<?> part = l.of("MadePartial", ClassFile.of().build(p, b -> b.withFlags(pub).withInterfaceSymbols(i).withMethodBody("<init>", ConstantDescs.MTD_void, pub, x -> x.aload(0).invokespecial(object, "<init>", ConstantDescs.MTD_void).return_())));
    Class<?> good = l.of("MadeGood", ClassFile.of().build(ClassDesc.of("MadeGood"), b -> b.withFlags(pub).withInterfaceSymbols(i).withMethodBody("<init>", ConstantDescs.MTD_void, pub, x -> x.aload(0).invokespecial(object, "<init>", ConstantDescs.MTD_void).return_())
        .withMethodBody("area", area, pub, x -> x.iload(1).iload(1).imul().ireturn())));
    call = caller.getMethod("call", Object.class, int.class); partialOne = part.getConstructor().newInstance(); goodOne = good.getConstructor().newInstance();
  }
  static java.lang.reflect.Method call; static Object partialOne, goodOne;
  static Object made(int i) throws Throwable {
    Object o = i % 4 == 0 ? goodOne : i % 4 == 1 ? "not one" : i % 4 == 2 ? partialOne : i % 8 == 3 ? null : goodOne;
    try { return call.invoke(null, o, i); } catch (java.lang.reflect.InvocationTargetException e) { return e.getCause().getClass().getName(); }
  }
  // Classes that come and go, with the same names and shapes, so that their memory is used again.
  static Object unloaded(int i) throws Exception {
    if (i % 4 != 0) return i;
    ClassDesc c = ClassDesc.of("MadeGone"), supplier = ClassDesc.of("java.util.function.IntSupplier");
    byte[] b = ClassFile.of().build(c, x -> x.withFlags(ClassFile.ACC_PUBLIC).withInterfaceSymbols(supplier).withMethodBody("<init>", ConstantDescs.MTD_void, ClassFile.ACC_PUBLIC, y -> y.aload(0).invokespecial(ConstantDescs.CD_Object, "<init>", ConstantDescs.MTD_void).return_())
        .withMethodBody("getAsInt", MethodTypeDesc.of(ConstantDescs.CD_int), ClassFile.ACC_PUBLIC, y -> y.loadConstant(i * 1001).ireturn()));
    IntSupplier s = (IntSupplier) new Made0().of("MadeGone", b).getConstructor().newInstance();
    int sum = 0;
    for (int k = 0; k < 30; k++) sum += supplied(s) + supplied(() -> i);
    if (i % 40 == 0) System.gc();
    return sum;
  }
  static int supplied(IntSupplier s) { sink++; return s.getAsInt() + 1; }

  // Method handles, lambdas and VarHandles, the linkTo* and invokeBasic they end in, and what they throw.
  static final MethodHandle MH_FIB, MH_AREA, MH_VIRT, MH_CTOR, MH_THROW; static final VarHandle VH_N, VH_A;
  static {
    try {
      MethodHandles.Lookup l = MethodHandles.lookup();
      MH_FIB = l.findStatic(JitProbeCalls.class, "fib", MethodType.methodType(int.class, int.class));
      MH_AREA = l.findVirtual(Shape.class, "area", MethodType.methodType(int.class, int.class));
      MH_VIRT = l.findVirtual(S0.class, "wide", MethodType.methodType(long.class, long.class, double.class));
      MH_CTOR = l.findConstructor(S1.class, MethodType.methodType(void.class, int.class));
      MH_THROW = MethodHandles.insertArguments(l.findStatic(JitProbeCalls.class, "down", MethodType.methodType(int.class, int.class, Shape.class)), 1, S4.A);
      VH_N = l.findVarHandle(V.class, "n", int.class); VH_A = MethodHandles.arrayElementVarHandle(long[].class);
    } catch (ReflectiveOperationException e) { throw new Error(e); }
  }
  static Object handles(int i) throws Throwable {
    S0 s = i % 9 == 8 ? null : i % 2 == 0 ? new S0(i) : (S1) MH_CTOR.invokeExact(i);
    long r = (int) MH_FIB.invokeExact(i % 7) + (long) MH_VIRT.invokeExact(s, (long) i, 1.5);
    r += (int) MH_AREA.invokeExact((Shape) (i % 3 == 0 ? S4.B : s), i);
    if (i % 5 == 4) r += (int) MH_THROW.invokeExact(i % 6);
    return r;
  }
  static Object vars(int i) {
    V v = new V(i); long[] a = new long[4];
    int old = (int) VH_N.getAndAdd(v, 5); boolean b = VH_N.compareAndSet(v, i + 5, i * 2), c = VH_N.compareAndSet(v, -1, 0); VH_N.setVolatile(v, (int) VH_N.getAcquire(v) + 1);
    VH_A.set(a, i % 4, (long) i); VH_A.getAndAdd(a, i % 4, 3L);
    try { VH_A.setVolatile(i % 6 == 5 ? null : a, i % 5, 9L); } catch (RuntimeException e) { return e.getClass().getSimpleName() + v.n; }
    return old + " " + b + c + v.n + Arrays.toString(a);
  }
  static Object lambdas(int i) {
    int k = i * 3; long w = i; IntBinaryOperator f = (x, y) -> { sink++; return x * k + y; }; Supplier<Object> s = () -> { sink++; return "v" + w; }; Function<Integer, Object> g = i % 11 == 10 ? null : S3::new; Runnable t = () -> { sink++; if (i % 13 == 12) throw new IllegalStateException("in lambda " + k); };
    t.run();
    return f.applyAsInt(i, 2) + " " + s.get() + g.apply(i) + i + 'c' + 2.5 + null + w;
  }
  static Object streams(int i) { return java.util.stream.IntStream.range(0, i % 30).filter(x -> x % 3 != 0).mapToObj(x -> "n" + x).collect(java.util.stream.Collectors.joining(",")); }

  // synchronized methods: the lock is held inside and let go on every way out.
  static class Sync {
    int n;
    synchronized int add(int k) { sink++; return n += k; }
    synchronized long wide(long a, double b) { sink++; if (a % 7 == 6) throw new IllegalStateException("in sync " + Thread.holdsLock(this)); return add((int) a) + (long) b; }
    synchronized Object ref(Object o) { sink++; return n % 2 == 0 ? o : this; }
    static synchronized boolean st(int k) { sink++; if (k % 5 == 4) return Thread.holdsLock(Sync.class); return held(Sync.class) && k > 3; }
    synchronized int nested(int d) { sink++; return d == 0 ? fib(4) : d % 2 == 0 ? nested(d - 1) + 1 : other(d - 1); }
    int other(int d) { sink++; synchronized (this) { return nested(d) * 2; } }
    synchronized float caught(int k) { sink++; try { return wide(k, 1); } catch (IllegalStateException e) { return -n; } }
    synchronized int waits(int k) throws InterruptedException { sink++; wait(1); return n + k; }
  }
  static boolean held(Object o) { return Thread.holdsLock(o); }
  static Object sync(int i) throws Exception {
    Sync s = i % 17 == 16 ? null : new Sync(); String r = "";
    r += s.add(i) + " " + s.caught(i) + " " + (s.ref("r") == s) + Sync.st(i) + s.nested(i % 6) + (i % 20 == 19 ? s.waits(3) : 0);
    r += held(s) + "" + held(Sync.class);
    long w; try { w = s.wide(i, i / 3d); } catch (IllegalStateException e) { r += held(s); throw e; }
    return r + w;
  }
  // Locks that are not let go of, or not by who took them: locked and returned, locked and thrown, unlocked twice.
  static MethodHandle left, leftThrow, twice;
  static void makeLocks() throws Exception {
    ClassDesc c = ClassDesc.of("MadeLocks"), object = ConstantDescs.CD_Object;
    MethodTypeDesc t = MethodTypeDesc.of(ConstantDescs.CD_int, object, ConstantDescs.CD_int);
    int st = ClassFile.ACC_PUBLIC | ClassFile.ACC_STATIC;
    Class<?> k = new Made0().of("MadeLocks", ClassFile.of().build(c, b -> b.withFlags(ClassFile.ACC_PUBLIC)
        .withMethodBody("left", t, st, x -> { var out = x.newLabel(); x.iload(1).iconst_3().irem().ifeq(out).aload(0).monitorenter().labelBinding(out).iload(1).ireturn(); })
        .withMethodBody("leftThrow", t, st, x -> x.aload(0).monitorenter().iload(1).iconst_0().idiv().ireturn())
        .withMethodBody("twice", MethodTypeDesc.of(ConstantDescs.CD_int, object, ConstantDescs.CD_int), st | ClassFile.ACC_SYNCHRONIZED, x -> { var out = x.newLabel(); x.iload(1).iconst_3().irem().ifne(out).aload(0).monitorenter().labelBinding(out).iload(1).ireturn(); })));
    MethodHandles.Lookup l = MethodHandles.lookup(); MethodType m = MethodType.methodType(int.class, Object.class, int.class);
    left = l.findStatic(k, "left", m); leftThrow = l.findStatic(k, "leftThrow", m); twice = l.findStatic(k, "twice", m);
  }
  static Object locks(int i) throws Throwable {
    Object o = new Object(); String r = "";
    for (MethodHandle h : new MethodHandle[] {left, leftThrow, twice}) {
      try { r += (int) h.invokeExact(o, i); } catch (IllegalMonitorStateException | ArithmeticException e) { r += e.getClass().getSimpleName(); }
      r += held(o) + " ";
    }
    return r + held(left.getClass());
  }
  // Threads: the same compiled code on each, a table and a stack of its own; locks fought over.
  static Object threads(int i) throws Exception {
    if (i % 50 != 49) return use(shape(i % 7), i);
    Thread[] t = new Thread[4]; long[] sums = new long[4]; Sync shared = new Sync(); long[] total = {0};
    for (int n = 0; n < 4; n++) { int me = n; t[n] = new Thread(() -> { long s = 0; for (int k = 0; k < 300; k++) { s = s * 31 + use(shape((k + me) % 7), k).hashCode() % 1000 + fib(8); shared.add(1); synchronized (total) { total[0] += k; } if (k == 150 && me == 0) System.gc(); } sums[me] = s; }); t[n].start(); }
    for (Thread x : t) x.join();
    return Arrays.toString(sums) + shared.n + " " + total[0];
  }

  public static void main(String[] args) throws Exception {
    make();
    makeLocks();
    run("types", i -> types(i));
    run("one", i -> one(i));
    run("many", i -> many(i));
    run("nulls", i -> nulls(i));
    run("lists", i -> lists(i));
    run("nullCalls", i -> nullCalls(i));
    run("thrown", i -> thrown(i));
    run("caughtInside", i -> caughtInside(i));
    run("rethrown", i -> rethrown(i));
    run("overflow", i -> overflow(i));
    run("collected", i -> collected(i));
    run("bad", i -> bad(i));
    run("late", i -> late(i));
    run("made", i -> made(i));
    run("unloaded", i -> unloaded(i));
    run("handles", i -> handles(i));
    run("vars", i -> vars(i));
    run("lambdas", i -> lambdas(i));
    run("streams", i -> streams(i));
    run("sync", i -> sync(i));
    run("locks", i -> locks(i));
    run("threads", i -> threads(i));
  }
}
