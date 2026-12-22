import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.function.IntUnaryOperator;

/**
 * One kind of bytecode or VM service per workload, a loop of it: which of them the JIT makes slow. Every
 * method is written so its result depends on every step (nothing to remove), and callees are made too large
 * to be copied into their caller where the call itself is what is measured.
 */
final class Ops {
  interface Shape { int area(int k); }
  static class Square implements Shape {
    int side = 3;
    public int area(int k) { return large(side, k); }
    synchronized int locked(int k) { return side + k; }
    final int small() { return side; }
  }
  static class Rect extends Square { @Override public int area(int k) { return large(side, k) + 1; } }
  static class Disc extends Square { @Override public int area(int k) { return large(side, k) + 2; } }
  static class Ring extends Square { @Override public int area(int k) { return large(side, k) + 3; } }

  /** 60-odd bytes of bytecode: a call, not a copy, in any compiler with HotSpot's or our limits. */
  static int large(int s, int k) {
    int r = s;
    if ((k & 1) == 0) r += k; else r ^= k;
    r = r * 31 + k; r ^= r >>> 7;
    if (r < 0) r = -r;
    r += k * 7; r ^= s << 3; r = r * 17 + 3; r ^= r >>> 11; r += s;
    return r;
  }
  static int tiny(int a, int b) { return a + b; }

  static int counter;
  static volatile int flag;

  static int arithInt(int n) { int x = 1; for (int i = 0; i < n; i++) { x ^= x << 13; x ^= x >>> 17; x ^= x << 5; } return x; }
  static long arithLong(int n) { long x = 1; for (int i = 0; i < n; i++) { x ^= x << 13; x ^= x >>> 7; x ^= x << 17; } return x; }
  static double arithDouble(int n) { double x = 1; for (int i = 0; i < n; i++) x = x * 0.999 + i * 0.5; return x; }
  static int divide(int n) { int x = 0; for (int i = 1; i <= n; i++) x += (x + 1_000_003) / i + (x % (i + 7)); return x; }
  static int tableswitch(int n) { int x = 0; for (int i = 0; i < n; i++) switch (i & 7) { case 0: x += 3; break; case 1: x ^= 5; break; case 2: x -= 7; break; case 3: x += i; break; case 4: x ^= i; break; default: x++; } return x; }
  static int arrayInt(int[] a, int n) { int t = 0; for (int i = 0; i < n; i++) { a[i & 1023] = i; t = t * 3 + a[(i & 1023) >> 1]; } return t; }
  static int arrayByte(byte[] a, int n) { int t = 0; for (int i = 0; i < n; i++) t += a[i & 1023]; return t; }
  static int arrayRefStore(Object[] a, Object o, int n) { for (int i = 0; i < n; i++) a[i & 1023] = o; return a[5] == o ? 1 : 0; }
  static int field(Square s, int n) { int old = s.side; for (int i = 0; i < n; i++) s.side += i; int r = s.side; s.side = old; return r; }
  static int fieldStatic(int n) { counter = 0; for (int i = 0; i < n; i++) counter += i; return counter; }
  static int fieldVolatile(int n) { flag = 0; for (int i = 0; i < n; i++) flag = flag + i; return flag; }
  static int callTiny(int n) { int t = 0; for (int i = 0; i < n; i++) t = tiny(t, i); return t; }
  static int callStatic(int n) { int t = 0; for (int i = 0; i < n; i++) t += large(i, t); return t; }
  static int callVirtual(Square[] s, int n) { int t = 0; for (int i = 0; i < n; i++) t += s[i & 3].area(t); return t; }
  static int callVirtualOne(Square s, int n) { int t = 0; for (int i = 0; i < n; i++) t += s.area(t); return t; }
  static int callInterface(Shape[] s, int n) { int t = 0; for (int i = 0; i < n; i++) t += s[i & 3].area(t); return t; }
  static int callInterfaceOne(Shape s, int n) { int t = 0; for (int i = 0; i < n; i++) t += s.area(t); return t; }
  static int callLambda(IntUnaryOperator f, int n) { int t = 0; for (int i = 0; i < n; i++) t = f.applyAsInt(t); return t; }
  static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
  static int handle(MethodHandle h, int n) { try { int t = 0; for (int i = 0; i < n; i++) t += (int) h.invokeExact(i, t); return t; } catch (Throwable e) { throw new AssertionError(e); } }
  static int reflect(Method m, int n) { try { int t = 0; for (int i = 0; i < n; i++) t += (Integer) m.invoke(null, i, t); return t; } catch (ReflectiveOperationException e) { throw new AssertionError(e); } }
  static int lockMethod(Square s, int n) { int t = 0; for (int i = 0; i < n; i++) t += s.locked(i); return t; }
  static int lockBlock(Square s, int n) { int t = 0; for (int i = 0; i < n; i++) synchronized (s) { t += s.side; } return t; }
  static int newObject(int n) { int t = 0; for (int i = 0; i < n; i++) { Square s = new Square(); s.side = i; t += s.small(); } return t; }
  static int newArray(int n) { int t = 0; for (int i = 0; i < n; i++) { int[] a = new int[4]; a[i & 3] = i; t += a[1]; } return t; }
  static int newObjectArray(int n) { int t = 0; for (int i = 0; i < n; i++) { Object[] a = new Object[3]; a[i % 3] = a; t += a[1] == null ? 1 : 2; } return t; }
  static int cast(Object[] o, int n) { int t = 0; for (int i = 0; i < n; i++) t += ((Square) o[i & 3]).side; return t; }
  static int castInterface(Object[] o, int n) { int t = 0; for (int i = 0; i < n; i++) if (o[i & 7] instanceof Shape s) t += s == o[0] ? 2 : 1; return t; }
  static int thrown(int n) { int t = 0; for (int i = 0; i < n; i++) try { raise(i); } catch (IllegalStateException e) { t += i; } return t; }
  static final IllegalStateException RAISED = new IllegalStateException();
  static void raise(int i) { if (i >= 0) throw RAISED; }
  static int stringEquals(String[] s, int n) { int t = 0; for (int i = 0; i < n; i++) if (s[i & 7].equals(s[(i + 8) & 15])) t++; return t; }
  static int stringChars(String s, int n) { int t = 0; for (int i = 0; i < n; i++) t += s.charAt(i & 63); return t; }
  static int listGet(ArrayList<Integer> l, int n) { int t = 0; for (int i = 0; i < n; i++) t += l.get(i & 255); return t; }
  static int listIterate(ArrayList<Integer> l, int n) { int t = 0; for (int k = 0; k < n; k += 256) for (Integer x : l) t += x; return t; }
  static int mapGet(HashMap<Integer, Integer> m, int n) { int t = 0; for (int i = 0; i < n; i++) t += m.get(i & 255); return t; }
  static int copySmall(int[] a, int[] b, int n) { for (int i = 0; i < n; i++) { a[3] = i; System.arraycopy(a, 0, b, 0, 16); } return b[3]; }
  static int copyLarge(int[] a, int[] b, int n) { for (int i = 0; i < n; i++) { a[3] = i; System.arraycopy(a, 0, b, 0, 1024); } return b[3]; }
  static int identityHash(Object o, int n) { int t = 0, h = System.identityHashCode(o); for (int i = 0; i < n; i++) if (System.identityHashCode(o) == h) t++; return t; }
  static int isInstance(Class<?> c, Object[] o, int n) { int t = 0; for (int i = 0; i < n; i++) if (c.isInstance(o[i & 7])) t++; return t; }
  static int currentThread(int n) { int t = 0; Thread me = Thread.currentThread(); for (int i = 0; i < n; i++) if (Thread.currentThread() == me) t++; return t; }
  static int bits(int n) { int t = 0; for (int i = 1; i <= n; i++) t += Integer.numberOfTrailingZeros(i) + Integer.bitCount(i) + Long.numberOfLeadingZeros(i); return t; }
  static int math(int n) { int t = 0; for (int i = 1; i <= n; i++) t += (int) Math.sqrt(i) + Math.max(t & 7, i & 15) + Math.abs(i - 9); return t; }
  static final java.util.concurrent.atomic.AtomicInteger ATOMIC = new java.util.concurrent.atomic.AtomicInteger();
  static int atomic(int n) { ATOMIC.set(0); for (int i = 0; i < n; i++) ATOMIC.incrementAndGet(); return ATOMIC.get(); }

  static void register() throws Throwable {
    Square[] four = { new Square(), new Rect(), new Disc(), new Ring() };
    Object[] mixed = { four[0], "a", four[1], 2, four[2], 'c', four[3], 4L };
    int[] ints = new int[1024], other = new int[1024];
    byte[] bytes = new byte[1024];
    for (int i = 0; i < 1024; i++) bytes[i] = (byte) (i * 31);
    Object[] refs = new Object[1024];
    ArrayList<Integer> list = new ArrayList<>();
    HashMap<Integer, Integer> map = new HashMap<>();
    for (int i = 0; i < 256; i++) { list.add(i); map.put(i, i * 3); }
    String[] words = new String[16];
    for (int i = 0; i < 16; i++) words[i] = new String("some-key-of-a-map-" + (i & 7) % 5);
    String text = "The quick brown fox jumps over the lazy dog, and then goes home.".substring(0, 64);
    MethodHandle h = MethodHandles.lookup().findStatic(Ops.class, "large", MethodType.methodType(int.class, int.class, int.class));
    Method m = Ops.class.getDeclaredMethod("large", int.class, int.class);
    int n = 2048;
    // One activation, entered once: only on-stack replacement compiles its first run (the "first" column).
    Bench.add("one-long-loop", 3_000_000, k -> { int x = 1; for (int i = 0; i < k; i++) { x ^= x << 13; x ^= x >>> 17; x ^= x << 5; } return x; });
    Bench.add("int-arithmetic", n, k -> arithInt((int) k));
    Bench.add("long-arithmetic", n, k -> arithLong((int) k));
    Bench.add("double-arithmetic", n, k -> Double.doubleToLongBits(arithDouble((int) k)));
    Bench.add("int-divide", n, k -> divide((int) k));
    Bench.add("switch", n, k -> tableswitch((int) k));
    Bench.add("bit-counting", n, k -> bits((int) k));
    Bench.add("math-functions", n, k -> math((int) k));
    Bench.add("array-int", n, k -> arrayInt(ints, (int) k));
    Bench.add("array-byte", n, k -> arrayByte(bytes, (int) k));
    Bench.add("array-ref-store", n, k -> arrayRefStore(refs, four, (int) k));
    Bench.add("field", n, k -> field(four[0], (int) k));
    Bench.add("field-static", n, k -> fieldStatic((int) k));
    Bench.add("field-volatile", n, k -> fieldVolatile((int) k));
    Bench.add("call-tiny", n, k -> callTiny((int) k));
    Bench.add("call-static", n, k -> callStatic((int) k));
    Bench.add("call-virtual-1-class", n, k -> callVirtualOne(four[1], (int) k));
    Bench.add("call-virtual-4-classes", n, k -> callVirtual(four, (int) k));
    Bench.add("call-interface-1-class", n, k -> callInterfaceOne(four[1], (int) k));
    Bench.add("call-interface-4-classes", n, k -> callInterface(four, (int) k));
    Bench.add("call-lambda", n, k -> callLambda(x -> x * 31 + (int) k, (int) k));
    Bench.add("call-recursive", 1973, k -> fib(16) + k);
    Bench.add("method-handle", n, k -> handle(h, (int) k));
    Bench.add("reflection", n, k -> reflect(m, (int) k));
    Bench.add("synchronized-method", n, k -> lockMethod(four[0], (int) k));
    Bench.add("synchronized-block", n, k -> lockBlock(four[0], (int) k));
    Bench.add("atomic-increment", n, k -> atomic((int) k));
    Bench.add("new-object", n, k -> newObject((int) k));
    Bench.add("new-int-array", n, k -> newArray((int) k));
    Bench.add("new-ref-array", n, k -> newObjectArray((int) k));
    Bench.add("cast-class", n, k -> cast(four, (int) k));
    Bench.add("instanceof-interface", n, k -> castInterface(mixed, (int) k));
    Bench.add("exception-thrown", n, k -> thrown((int) k));
    Bench.add("string-equals", n, k -> stringEquals(words, (int) k));
    Bench.add("string-charAt", n, k -> stringChars(text, (int) k));
    Bench.add("list-get", n, k -> listGet(list, (int) k));
    Bench.add("list-iterate", n, k -> listIterate(list, (int) k));
    Bench.add("hashmap-get", n, k -> mapGet(map, (int) k));
    Bench.add("arraycopy-16", n, k -> copySmall(ints, other, (int) k));
    Bench.add("arraycopy-1024", n, k -> copyLarge(ints, other, (int) k));
    Bench.add("native-identityHashCode", n, k -> identityHash(four, (int) k));
    Bench.add("native-Class.isInstance", n, k -> isInstance(Shape.class, mixed, (int) k));
    Bench.add("native-currentThread", n, k -> currentThread((int) k));
  }
}
