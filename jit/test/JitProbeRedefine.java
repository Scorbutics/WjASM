import java.io.InputStream;
import java.lang.instrument.*;

/**
 * Classes redefined (java.lang.instrument) under compiled callers: static, virtual and interface calls, some with the callee
 * compiled in their place, must go to the new version from the next call on. Its own agent. Run by jit/test/jvm.sh.
 */
public class JitProbeRedefine {
  static Instrumentation tools;
  public static void premain(String args, Instrumentation i) { tools = i; }
  interface Op { int f(int k); }
  /** Its methods add 1111; the versions that replace it, another number of as many digits. */
  static class Guest implements Op {
    static int s(int k) { return k + 1111; }
    int v(int k) { return k * 2 + 1111; }
    public int f(int k) { return k * 3 + 1111; }
    static int large(int k) { int t = k; for (int i = 0; i < 3; i++) t = t * 5 + (t >>> 3) + 1111; return t; }
  }
  static class Other extends Guest { int v(int k) { return -k; } public int f(int k) { return ~k; } }
  static int st(int k) { return Guest.s(k) + 1; }
  static int vi(Guest g, int k) { return g.v(k) + 1; }
  static int in(Op o, int k) { return o.f(k) + 1; }
  static int la(int k) { return Guest.large(k) + 1; }
  static int run(Guest g, int n) { int t = 0; for (int i = 0; i < n; i++) t = t * 31 + st(i) + vi(g, i) * 3 + in(g, i) * 5 + la(i) * 7; return t; }

  static byte[] version(int number) throws Exception {
    byte[] b;
    try (InputStream in = JitProbeRedefine.class.getResourceAsStream("JitProbeRedefine$Guest.class")) { b = in.readAllBytes(); }
    int found = 0;
    for (int i = 0; i + 2 < b.length; i++) if (b[i] == 0x11 && b[i + 1] == (byte) (1111 >> 8) && b[i + 2] == (byte) 1111) { b[i + 1] = (byte) (number >> 8); b[i + 2] = (byte) number; found++; }
    if (found != 4) throw new IllegalStateException("" + found);
    return b;
  }
  public static void main(String[] args) throws Exception {
    Guest g = new Guest();
    System.out.println("first " + run(g, 6000));
    for (int v = 2222; v < 7000; v += 1111) {
      tools.redefineClasses(new ClassDefinition(Guest.class, version(v)));
      System.out.println("version " + v + ": " + st(1) + " " + vi(g, 1) + " " + in(g, 1) + " " + la(1) + ", " + run(g, 3000) + " " + run(new Other(), 500));
      if (v == 4444) System.gc();
    }
  }
}
