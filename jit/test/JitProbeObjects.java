// Milestone 4 of docs/jit.md: what touches the VM. Every method here (its holder's name starts with
// JitProbe, so -Djit.only=JitProbe compiles them all) runs compiled in the JIT site; main prints answers
// that jit/test/jvm.sh compares with the host JVM's. Objects, fields of every type, virtual, interface,
// static and special calls, lambdas and string concatenation (invokedynamic), arrays of every type,
// exceptions thrown and caught in compiled code, monitors, floats and doubles, and a GC in the middle of
// it all, with references live in locals and on the stack.
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.function.IntBinaryOperator;
import java.util.function.Supplier;

public class JitProbeObjects {
  interface Shape { double area(); default String name() { return getClass().getSimpleName(); } }
  static abstract class Base implements Shape {
    static int made;
    final int id;
    Base() { id = ++made; }
    public String toString() { return name() + "#" + id + "(" + String.format("%.3f", area()) + ")"; }
  }
  static final class Circle extends Base { final double r; Circle(double r) { this.r = r; } public double area() { return Math.PI * r * r; } }
  static final class Rect extends Base {
    float w, h;
    Rect(float w, float h) { this.w = w; this.h = h; }
    public double area() { return w * h; }
    public String name() { return "Rect" + (w == h ? "[square]" : ""); }
  }

  static class Fields {
    boolean z; byte b; char c; short s; int i; long j; float f; double d; Object o; int[] a;
    volatile int vi; volatile long vj; volatile Object vo;
    static boolean sz; static byte sb; static char sc; static short ss; static int si; static long sj; static float sf;
    static double sd; static Object so;
  }

  static String fields(int k) {
    Fields x = new Fields();
    x.z = (k & 1) != 0; x.b = (byte) (k * 37); x.c = (char) (k * 1000 + 65); x.s = (short) (k * 3001); x.i = k * 7;
    x.j = (long) k << 33; x.f = k / 3f; x.d = k / 7.0; x.o = "o" + k; x.a = new int[] {k, k + 1};
    x.vi = -k; x.vj = -((long) k << 40); x.vo = x.o;
    Fields.sz = !x.z; Fields.sb = (byte) (x.b + 1); Fields.sc = (char) (x.c + 1); Fields.ss = (short) (x.s + 1); Fields.si = x.i + 1;
    Fields.sj = x.j + 1; Fields.sf = x.f + 1; Fields.sd = x.d + 1; Fields.so = x;
    Fields y = (Fields) Fields.so;
    return y.z + " " + y.b + " " + (int) y.c + " " + y.s + " " + y.i + " " + y.j + " " + y.f + " " + y.d + " " + y.o + " " + y.a[1]
        + " " + y.vi + " " + y.vj + " " + (y.vo == y.o) + " | " + Fields.sz + " " + Fields.sb + " " + (int) Fields.sc + " " + Fields.ss
        + " " + Fields.si + " " + Fields.sj + " " + Fields.sf + " " + Fields.sd;
  }

  static String shapes(int n) {
    List<Shape> list = new ArrayList<>();
    for (int i = 0; i < n; i++) list.add(i % 3 == 0 ? new Circle(i * 0.5) : new Rect(i, i % 2 == 0 ? i : i + 1));
    double total = 0;
    StringBuilder names = new StringBuilder();
    for (Shape s : list) { total += s.area(); names.append(s.name().charAt(0)); }
    Shape biggest = null;
    for (Shape s : list) if (biggest == null || s.area() > biggest.area()) biggest = s;
    return String.format("%.4f", total) + " " + names + " " + (biggest instanceof Rect) + " " + (biggest == null ? "-" : biggest.name());
  }

  static String arrays(int n) {
    boolean[] z = new boolean[n]; byte[] b = new byte[n]; char[] c = new char[n]; short[] s = new short[n];
    int[] i = new int[n]; long[] j = new long[n]; float[] f = new float[n]; double[] d = new double[n]; String[] o = new String[n];
    for (int k = 0; k < n; k++) {
      z[k] = k % 3 == 0; b[k] = (byte) (k * 77); c[k] = (char) (40000 + k); s[k] = (short) (k * -999); i[k] = k * k;
      j[k] = (long) k * k * k * 1000003L; f[k] = k * 0.1f; d[k] = Math.sqrt(k); o[k] = Integer.toHexString(k * 4099);
    }
    long sum = 0;
    double fs = 0;
    for (int k = 0; k < n; k++) { sum += (z[k] ? 1 : 0) + b[k] + c[k] + s[k] + i[k] + j[k]; fs += f[k] + d[k]; }
    int[][] grid = new int[3][n];
    long[][][] cube = new long[2][3][4];
    for (int r = 0; r < 3; r++) for (int k = 0; k < n; k++) grid[r][k] = r * n + k;
    cube[1][2][3] = sum;
    Object[] objs = o;
    String ase;
    try { objs[0] = Integer.valueOf(1); ase = "stored"; } catch (ArrayStoreException e) { ase = "ASE"; }
    return sum + " " + String.format("%.5f", fs) + " " + o[n - 1] + " " + grid[2][n - 1] + " " + cube[1][2][3] + " " + ase
        + " " + z.length + i.getClass().getSimpleName() + grid.length + cube[0].length;
  }

  // Booleans stored through a byte store keep their low bit (bastore on a boolean[]).
  static int boolMask() { boolean[] z = new boolean[4]; byte[] b = new byte[4]; z[0] = true; b[0] = (byte) 0xfe; return (z[0] ? 1 : 0) + b[0]; }

  static String exceptions(int k) {
    StringBuilder out = new StringBuilder();
    try { Object o = k > 0 ? null : "x"; out.append(o.hashCode()); } catch (NullPointerException e) { out.append("NPE "); }
    try { int[] a = new int[k]; out.append(a[k]); } catch (ArrayIndexOutOfBoundsException e) { out.append("AIOOBE:" + e.getMessage() + " "); }
    try { out.append(10 / (k - k)); } catch (ArithmeticException e) { out.append("AE:" + e.getMessage() + " "); }
    try { Object o = "s"; out.append(((Integer) o).intValue()); } catch (ClassCastException e) { out.append("CCE "); }
    try { throwDeep(k); } catch (IllegalStateException e) { out.append("ISE:" + e.getMessage() + " "); }
    try { new int[-k - 1].clone(); } catch (NegativeArraySizeException e) { out.append("NASE "); }
    int f = 0;
    for (int r = 0; r < 3; r++) {
      try { if (r == 1) throw new RuntimeException("r" + r); f += r; }
      catch (RuntimeException e) { f += 100; }
      finally { f += 1000; }
    }
    out.append(f);
    try { out.append(" ").append(uncaught(k)); } catch (UnsupportedOperationException e) { out.append(" UOE:").append(e.getMessage()); }
    return out.toString();
  }
  static void throwDeep(int k) { if (k < 5) throwDeep(k + 1); else throw new IllegalStateException("deep" + k); }
  static int uncaught(int k) { int[] a = {1, 2, 3}; long x = a[k % 3] * 1000L; if (x > 0) throw new UnsupportedOperationException("u" + x); return (int) x; }

  static final Object LOCK = new Object();
  static int counter;
  static int monitors(int n) {
    for (int i = 0; i < n; i++) { synchronized (LOCK) { counter += i; synchronized (Fields.class) { counter ^= i; } } }
    try { synchronized (LOCK) { if (n > 2) throw new IllegalArgumentException(); } } catch (IllegalArgumentException e) { counter++; }
    return counter;
  }

  static String floats(float a, double b) {
    float nan = Float.NaN;
    return (a / 0f) + " " + (-a / 0f) + " " + (a % 2.5f) + " " + (b % -1.5) + " " + (int) (a * 1e10f) + " " + (long) (b * 1e30) + " "
        + (int) nan + " " + (long) Double.NaN + " " + (nan < a) + (nan > a) + (nan == nan) + (a >= a) + " " + Float.compare(a, nan) + " "
        + (float) b + " " + (double) a + " " + (char) a + " " + Math.round(a) + " " + Float.floatToIntBits(-0f) + " " + (0.1 + 0.2)
        + " " + (short) (b * 1000) + " " + (byte) (a * 9) + " " + (a < b ? 1 : a > b ? 2 : 3) + " " + (float) (1L << 62) + " " + (double) Long.MIN_VALUE;
  }

  static String lambdas(int n) {
    IntBinaryOperator op = n % 2 == 0 ? (x, y) -> x * y + n : Integer::sum;
    Supplier<String> s = () -> "s" + n;
    Map<String, Integer> m = new HashMap<>();
    for (int i = 0; i < n; i++) m.merge("k" + (i % 4), i, Integer::sum);
    int acc = 0;
    for (int i = 0; i < n; i++) acc = op.applyAsInt(acc, i);
    String kind = switch (s.get()) { case "s3" -> "three"; case "s4" -> "four"; default -> "other"; };
    return acc + " " + s.get() + " " + new java.util.TreeMap<>(m) + " " + kind;
  }

  // Long and double shuffles: dup2_x1, dup2_x2 and friends.
  static long[] LA = new long[4];
  static double[] DA = new double[4];
  long lf; double df;
  static String wide(long v, double w) {
    JitProbeObjects o = new JitProbeObjects();
    long r = LA[1] = v;
    double q = DA[2] = w;
    long t = o.lf = v + 1;
    double u = o.df += w;
    long[] la = LA;
    la[3] += la[1]++ + ++la[2];
    int big = 0;
    for (int i = 0; i < 300; i += 7) big += i;
    return r + " " + q + " " + t + " " + u + " " + LA[1] + " " + LA[3] + " " + big;
  }

  // References live across a GC: in locals, on the stack under a call, in a loop.
  static String gc(int n) {
    String a = "keep" + n;
    Object[] hold = new Object[64];
    StringBuilder sb = new StringBuilder();
    for (int i = 0; i < n; i++) {
      hold[i % 64] = new int[1000 + i];
      if (i % 50 == 0) System.gc();
      sb.append(a.length() + ((int[]) hold[i % 64]).length > 0 ? "" : "?");
    }
    String b = a + concat(new StringBuilder("x"), collect(), a);
    long live = 0;
    for (Object o : hold) live += o == null ? 0 : ((int[]) o).length;
    return b + " " + live + sb;
  }
  static String collect() { System.gc(); return "-gc-"; }
  static String concat(StringBuilder s, String t, String u) { return s.append(t).append(u).toString(); }

  static int recurse(int n) { return n <= 1 ? n : recurse(n - 1) + recurse(n - 2); }

  static String r(Supplier<Object> c) {
    try { return String.valueOf(c.get()); } catch (Throwable e) { return "threw " + e; }
  }

  public static void main(String[] args) {
    for (int k : new int[] {0, 1, 2, 3, 7, 12}) {
      System.out.println("fields(" + k + ")=" + r(() -> fields(k)));
      System.out.println("shapes(" + k + ")=" + r(() -> shapes(k)));
      System.out.println("arrays(" + (k + 1) + ")=" + r(() -> arrays(k + 1)));
      System.out.println("exceptions(" + k + ")=" + r(() -> exceptions(k)));
      System.out.println("monitors(" + k + ")=" + r(() -> monitors(k)));
      System.out.println("lambdas(" + k + ")=" + r(() -> lambdas(k)));
      System.out.println("recurse(" + k + ")=" + r(() -> recurse(k)));
    }
    System.out.println("boolMask=" + boolMask());
    float[] fs = {0f, 1.5f, -2.75f, 3e9f, Float.MIN_VALUE, Float.MAX_VALUE};
    double[] ds = {0, -0.0, 1e-300, 7.25, -1e20, Double.MAX_VALUE};
    for (float a : fs) for (double b : ds) System.out.println("floats(" + a + "," + b + ")=" + r(() -> floats(a, b)));
    System.out.println("wide=" + r(() -> wide(Long.MAX_VALUE - 3, 2.5)));
    System.out.println("gc=" + r(() -> gc(400)));
    System.out.println("recurse(22)=" + recurse(22));
  }
}
