/**
 * Calls that were not resolved when their caller was compiled (each class below is first used by the call), so that the
 * VM makes them from compiled code: a collection walks the caller's frame there, and a stack trace names its line.
 * jit/test/jvm.sh compiles every method at its first call, and compares the answers.
 */
public class JitProbeUnresolved {
  interface Op { Object f(Object a, long b); }
  static class Static { static Object f(Object a, long b) { return look(a, b); } }
  static class Special { final Object r; Special(Object a, long b) { r = look(a, b); } }
  static class Virtual { Object f(Object a, long b) { return look(a, b); } }
  static class Interface implements Op { public Object f(Object a, long b) { return look(a, b); } }
  static class Sync { static synchronized Object f(Object a, long b) { return look(a, b); } }
  static class Throws { static Object f(Object a, long b) { look(a, b); throw new IllegalStateException("thrown " + b); } }

  static Object look(Object a, long b) {
    System.gc();
    StringBuilder s = new StringBuilder();
    for (StackTraceElement e : new Throwable().getStackTrace()) s.append(' ').append(e.getMethodName()).append(':').append(e.getLineNumber());
    return a + " " + b + s;
  }
  // Locals and stack of every kind live across each call.
  static String byStatic(String x, int n) { long l = n * 7L; double d = n / 3.0; Object r = x + n + Static.f(x, l); return r + " " + l + " " + d + x; }
  static String bySpecial(String x, int n) { long l = n * 7L; double d = n / 3.0; Object r = x + n + new Special(x, l).r; return r + " " + l + " " + d + x; }
  static String byVirtual(String x, int n) { long l = n * 7L; double d = n / 3.0; Object r = x + n + new Virtual().f(x, l); return r + " " + l + " " + d + x; }
  static String byInterface(String x, int n, Op o) { long l = n * 7L; double d = n / 3.0; Object r = x + n + o.f(x, l); return r + " " + l + " " + d + x; }
  static String byLambda(String x, int n) { long l = n * 7L; Op o = (a, b) -> look(a, b + l); return x + n + o.f(x, l) + " " + l + x; }
  static String bySync(String x, int n) { long l = n * 7L; double d = n / 3.0; Object r = x + n + Sync.f(x, l); return r + " " + l + " " + d + x; }
  static String byThrows(String x, int n) {
    long l = n * 7L;
    try { return "" + Throws.f(x, l); }
    catch (IllegalStateException e) { return e.getMessage() + " " + e.getStackTrace()[1] + " " + l + x; }
  }
  public static void main(String[] args) {
    for (int i = 0; i < 3; i++) {
      System.out.println("static " + byStatic("a" + i, i));
      System.out.println("special " + bySpecial("b" + i, i));
      System.out.println("virtual " + byVirtual("c" + i, i));
      System.out.println("interface " + byInterface("d" + i, i, new Interface()));
      System.out.println("lambda " + byLambda("e" + i, i));
      System.out.println("sync " + bySync("f" + i, i));
      System.out.println("throws " + byThrows("g" + i, i));
    }
  }
}
