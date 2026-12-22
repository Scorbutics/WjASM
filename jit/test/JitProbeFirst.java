/**
 * A process whose first compiled method makes an interface call first of all: what compiled code is given then
 * (the interface cache's address) has to be there already. jit/test/jvm.sh compares the answer, and counts in the log
 * how many calls the cache did not answer.
 */
public class JitProbeFirst {
  interface Op { int f(int a, int b); }
  static class Mix implements Op { int k; public int f(int a, int b) { for (int i = 0; i < 1; i++) k += a; return k ^ b; } }
  static int first(Op o, int n) { return o.f(n, 3) + o.f(n, 5); }
  public static void main(String[] args) {
    Op o = new Mix();
    int s = 0;
    for (int i = 0; i < 5000; i++) s = s * 31 + first(o, i);
    System.out.println("first " + s);
  }
}
