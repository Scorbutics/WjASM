/** Calls between compiled methods: static, special, virtual and interface ones, and a recursion. ms per round, and the sums (the host JVM's). */
public class CallBench {
  interface Shape { int area(int k); }
  static class Sq implements Shape { final int s; Sq(int s) { this.s = s; } public int area(int k) { return s * s + k; } int twice(int k) { return area(k) + area(k + 1); } }
  static final class Rect extends Sq { final int h; Rect(int s, int h) { super(s); this.h = h; } @Override public int area(int k) { return s * h + k; } }
  static int add(int a, int b) { return a + b; }
  static long mix(long a, int b, double c) { return a * 31 + b + (long) c; }
  static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
  static long round(Sq[] sq, Shape[] sh) {
    long sum = 0;
    for (int i = 0; i < 10_000; i++) {
      sum = add((int) sum, i); sum = mix(sum, i, 1.5);
      sum += sq[i & 1].twice(i); sum += sh[i & 1].area(i);
    }
    return sum + fib(15);
  }
  public static void main(String[] a) {
    Sq[] sq = { new Sq(3), new Rect(4, 5) }; Shape[] sh = { sq[1], sq[0] };
    for (int r = 0; r < 8; r++) {
      long t0 = System.nanoTime(), sum = 0;
      for (int k = 0; k < 40; k++) sum = sum * 7 + round(sq, sh);
      System.out.println("round " + r + ": " + (System.nanoTime() - t0) / 1_000_000 + " ms, " + sum);
    }
  }
}
