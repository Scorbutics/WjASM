/**
 * A process whose first compiled method makes an interface call first of all: what compiled code is given then
 * (the interface cache's address) has to be there already. jit/test/jvm.sh compares the answer, and counts in the log
 * how many calls the cache did not answer.
 */
public class JitProbeFirst {
  interface Op { int f(int a, int b); }
  static class Mix implements Op { int k; public int f(int a, int b) { for (int i = 0; i < 1; i++) k += a; return k ^ b; } }
  // Too long to be compiled in its caller, which would look at its calls first.
  static int first(Op o, int n) {
    int r = o.f(n, 3) + o.f(n, 5);
    for (int i = 0; i < 3; i++) r = r * 31 + (r >>> 7) + (n ^ i) * 1000003 - (r << 3) + (n >> i) * 65537 + (r ^ 123456789);
    return r;
  }
  public static void main(String[] args) {
    Op o = new Mix();
    int s = 0;
    for (int i = 0; i < 5000; i++) s = s * 31 + first(o, i);
    System.out.println("first " + s);
  }
}
