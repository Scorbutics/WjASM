// Leaf methods (int and long code) for the JIT: jit/test/jvm.sh runs them compiled in the JIT site and
// compares main's answers with the host JVM's.
public class JitProbe {
  static int sumTo(int n) { int s = 0; for (int i = 0; i <= n; i++) s += i; return s; }
  static long mix(long a, int s) { return (a << s) ^ (a >>> (s + 3)) ^ (a >> 7) ^ ~a; }
  static int gcd(int a, int b) { while (b != 0) { int t = a % b; a = b; b = t; } return a < 0 ? -a : a; }
  static int collatz(int n) { int steps = 0; long x = n; while (x != 1 && steps < 10000) { x = (x & 1) == 0 ? x / 2 : 3 * x + 1; steps++; } return steps; }
  static int classify(int x) {
    switch (x) { case 0: return 10; case 1: return 11; case 2: return 12; case 3: case 4: return 34; default: return -1; }
  }
  static int sparse(int x) {
    switch (x) { case -1000: return 1; case 7: return 2; case 1 << 20: return 3; case Integer.MIN_VALUE: return 4; default: return 0; }
  }
  static int divs(int a, int b) { return a / b * 31 + a % b; }
  static long ldivs(long a, long b) { return a / b * 31 + a % b; }
  static long fact(int n) { long r = 1; for (int i = 2; i <= n; i++) r *= i; return r; }
  static int bits(int x) { return (byte) x * 1000003 + (short) x * 31 + (char) x; }
  static int nested(int n) { int c = 0; for (int i = 0; i < n; i++) for (int j = i; j < n; j++) if (((i * j) & 3) == 1) c += j - i; else c--; return c; }
  static int cmpLong(long a, long b) { if (a < b) return -1; if (a == b) return 0; return a > b ? 1 : 99; }
  static int shifts(int x, int s) { return (x << s) + (x >> s) + (x >>> s) + (x << -s); }
  static long hash(long seed, int rounds) {
    long h = seed;
    for (int i = 0; i < rounds; i++) { h ^= h >>> 33; h *= 0xff51afd7ed558ccdL; h ^= h >>> 33; h *= 0xc4ceb9fe1a85ec53L; h ^= h >>> 33; }
    return h;
  }
  static int bigConst(int x) { return x * 1234567 + 99999 - 70000; }

  static final int[] INTS = {0, 1, 2, 3, 4, 5, 7, 12, -1, -7, 100, 1000, -1000, 1 << 20, Integer.MAX_VALUE, Integer.MIN_VALUE};
  static final long[] LONGS = {0, 1, -1, 3, 1L << 40, -(1L << 40), Long.MAX_VALUE, Long.MIN_VALUE, 123456789012345L};

  static String r(java.util.concurrent.Callable<Object> c) {
    try { return String.valueOf(c.call()); } catch (ArithmeticException e) { return "ArithmeticException"; } catch (Exception e) { return e.toString(); }
  }

  public static void main(String[] args) {
    for (int a : INTS) {
      System.out.println("sumTo(" + a + ")=" + (a >= 0 && a <= 100000 ? r(() -> sumTo(a)) : "skip"));
      System.out.println("gcdSelf(" + a + ")=" + r(() -> gcd(a, 12)));
      System.out.println("collatz(" + a + ")=" + (a > 0 && a < 100000 ? r(() -> collatz(a)) : "skip"));
      System.out.println("classify(" + a + ")=" + r(() -> classify(a)));
      System.out.println("sparse(" + a + ")=" + r(() -> sparse(a)));
      System.out.println("fact(" + a + ")=" + (a >= 0 && a <= 30 ? r(() -> fact(a)) : "skip"));
      System.out.println("bits(" + a + ")=" + r(() -> bits(a)));
      System.out.println("nested(" + a + ")=" + (a >= 0 && a <= 200 ? r(() -> nested(a)) : "skip"));
      System.out.println("bigConst(" + a + ")=" + r(() -> bigConst(a)));
      for (int b : new int[] {0, 1, -1, 3, -7, 31, 33}) {
        System.out.println("divs(" + a + "," + b + ")=" + r(() -> divs(a, b)));
        System.out.println("shifts(" + a + "," + b + ")=" + r(() -> shifts(a, b)));
      }
    }
    for (long a : LONGS) {
      for (int s : new int[] {0, 1, 5, 63, 64, -1}) System.out.println("mix(" + a + "," + s + ")=" + r(() -> mix(a, s)));
      for (long b : LONGS) {
        System.out.println("cmpLong(" + a + "," + b + ")=" + r(() -> cmpLong(a, b)));
        System.out.println("ldivs(" + a + "," + b + ")=" + r(() -> ldivs(a, b)));
      }
      System.out.println("hash(" + a + ")=" + r(() -> hash(a, 5)));
    }
  }
}
