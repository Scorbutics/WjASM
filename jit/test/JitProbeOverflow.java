import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.ArrayList;
import java.util.List;
import java.util.function.IntUnaryOperator;

/**
 * Recursion until the stack overflows, through every kind of call and with frames of several shapes, on the main thread
 * and on a new one: a StackOverflowError each time, first while the methods are cold, then compiled, then optimised by the
 * wasm engine, whose own stack must not end first. What is left works. Depths are not compared: they are the VM's own.
 * With -Dwarm=<n>, each is called n times first, a hundred deep, so that it overflows as compiled code
 * whatever the threshold.
 */
public class JitProbeOverflow {
  interface Rec { int go(int n); }
  interface Deep { int deep(int n); }
  static int sink;
  static int left;  // calls until STOP: never, but to warm up
  static final RuntimeException STOP = new RuntimeException("stop", null, false, false) { };
  static int warm;
  static int tiny(int n) { if (--left == 0) throw STOP; return tiny(n + 1) + 1; }
  static void nothing() { if (--left == 0) throw STOP; nothing(); }
  static synchronized int locked(int n) { if (--left == 0) throw STOP; return locked(n + 1) + 1; }
  static int caught(int n) { if (--left == 0) throw STOP; try { return caught(n + 1) + 1; } finally { sink++; } }
  static int mutualA(int n) { if (--left == 0) throw STOP; return mutualB(n + 1) + 1; }
  static int mutualB(int n) { return mutualA(n + 1) + 2; }
  // Few words of Java frame, many values live across the call.
  static int live(int a, int b) { if (--left == 0) throw STOP;
    return (a + b) * ((a ^ b) + (a - b) * ((a | b) + (a & b) * ((a << 1) + (b << 2) * ((a >> 1) + (b >> 3) * ((a * 3) + (b * 5) * ((a * 7) + (b * 9) * (live(a + 1, b) + 1)))))));
  }
  static final Object[] OBJECTS = new Object[24];
  static int references(Object a, Object[] o) { if (--left == 0) throw STOP;
    Object b = o[0], c = o[1], d = o[2], e = o[3], f = o[4], g = o[5], h = o[6], i = o[7], j = o[8], k = o[9], l = o[10], m = o[11], n = o[12], p = o[13], q = o[14], r = o[15], s = o[16], t = o[17], u = o[18], v = o[19];
    int x = references(a, o);
    return x + (b == c ? 1 : 0) + (d == e ? 1 : 0) + (f == g ? 1 : 0) + (h == i ? 1 : 0) + (j == k ? 1 : 0) + (l == m ? 1 : 0) + (n == p ? 1 : 0) + (q == r ? 1 : 0) + (s == t ? 1 : 0) + (u == v ? 1 : 0) + (a == b ? 1 : 0);
  }
  static double doubles(double a, double b) { if (--left == 0) throw STOP;
    double c = a * b, d = a + b, e = a - b, f = c * d, g = d * e, h = e + f, i = f - g, j = g * h, k = h + i, l = i * j;
    return doubles(a + 1, b) + c + d + e + f + g + h + i + j + k + l;
  }
  static long arguments(int a, long b, double c, Object d, float e, int f, long g, double h, Object i, float j) { if (--left == 0) throw STOP;
    return arguments(a + 1, b + 1, c, d, e, f, g, h, i, j) + a + b + f + g;
  }
  static int calls(int n) { if (--left == 0) throw STOP; int r = 0; if (n < 0) { r += tiny(n) + live(n, r) + locked(n); } r += calls(n + 1); if (n < 0) { r += mutualA(r) + caught(n); } return r; }
  static class A implements Deep {
    int virtual(int n) { if (--left == 0) throw STOP; return virtual(n + 1) + 1; }
    private int special(int n) { if (--left == 0) throw STOP; return special(n + 1) + 1; }
    synchronized int locked(int n) { if (--left == 0) throw STOP; return locked(n + 1) + 1; }
    public int deep(int n) { if (--left == 0) throw STOP; return ((Deep) this).deep(n + 1) + 1; }
  }
  static class B extends A { int virtual(int n) { return super.virtual(n + 1) + 1; } }
  static class Node { Node next; Node(int n) { if (--left == 0) throw STOP; next = new Node(n + 1); } }
  static IntUnaryOperator self;
  static int lambda(int n) { if (--left == 0) throw STOP; return self.applyAsInt(n); }
  static int capturing(int n) { if (--left == 0) throw STOP; IntUnaryOperator o = x -> capturing(x + n) + 1; return o.applyAsInt(1); }
  static MethodHandle exact, bound;
  static int handle(int n) throws Throwable { if (--left == 0) throw STOP; return (int) exact.invokeExact(n + 1) + 1; }
  int member(int n) throws Throwable { if (--left == 0) throw STOP; return (int) bound.invokeExact(n + 1) + 1; }
  static int reflected(int n) throws Exception { if (--left == 0) throw STOP; return (Integer) JitProbeOverflow.class.getDeclaredMethod("reflected", int.class).invoke(null, n + 1); }
  static int through(List<Integer> l, int n) { if (--left == 0) throw STOP; l.forEach(x -> through(l, x + 1)); return n; }
  static class Name { public String toString() { if (--left == 0) throw STOP; return "n" + this; } }

  interface Body { void run() throws Throwable; }
  static void overflows(String name, Body b) {
    int ok = 0; String other = "";
    for (int i = 0; i < warm && !name.equals("list"); i += 100) {
      left = 100;
      try { b.run(); } catch (Throwable t) { while (t.getCause() != null) t = t.getCause(); if (t != STOP) other += " warm " + t; }
    }
    left = 0;
    for (int i = 0; i < 12; i++) {
      try { b.run(); other += " returned"; }
      catch (StackOverflowError e) { ok++; }
      catch (Throwable t) {  // what the JDK makes of it, reflection say
        Throwable c = t;
        while (c.getCause() != null) c = c.getCause();
        if (c instanceof StackOverflowError) ok++; else other += " " + c;
      }
    }
    System.out.println(Thread.currentThread().getName() + " " + name + " " + ok + other + " " + works());
  }
  static int fine(int n) { return n == 0 ? 0 : fine(n - 1) + 1; }
  static int works() { return fine(500); }

  static void all() {
    overflows("tiny", () -> tiny(0));
    overflows("nothing", () -> nothing());
    overflows("locked", () -> locked(0));
    overflows("caught", () -> caught(0));
    overflows("mutual", () -> mutualA(0));
    overflows("live", () -> live(1, 2));
    overflows("doubles", () -> doubles(1, 2));
    overflows("references", () -> references("a", OBJECTS));
    overflows("arguments", () -> arguments(1, 2, 3, "4", 5, 6, 7, 8, "9", 10));
    overflows("calls", () -> calls(0));
    overflows("virtual", () -> new A().virtual(0));
    overflows("super", () -> new B().virtual(0));
    overflows("special", () -> new A().special(0));
    overflows("locked virtual", () -> new A().locked(0));
    overflows("interface", () -> new A().deep(0));
    overflows("constructor", () -> new Node(0));
    overflows("lambda", () -> lambda(0));
    overflows("capturing", () -> capturing(0));
    overflows("handle", () -> handle(0));
    overflows("bound handle", () -> new JitProbeOverflow().member(0));
    overflows("reflected", () -> reflected(0));
    overflows("forEach", () -> through(List.of(1), 0));
    overflows("toString", () -> new Name().toString());
    overflows("list", () -> { List<Object> l = new ArrayList<>(); l.add(l); l.hashCode(); });
  }
  public static void main(String[] args) throws Throwable {
    warm = Integer.getInteger("warm", 0);
    self = n -> lambda(n + 1) + 1;
    MethodType t = MethodType.methodType(int.class, int.class);
    exact = MethodHandles.lookup().findStatic(JitProbeOverflow.class, "handle", t);
    bound = MethodHandles.lookup().findVirtual(JitProbeOverflow.class, "member", t).bindTo(new JitProbeOverflow());
    all();
    Thread other = new Thread(JitProbeOverflow::all, "other");
    other.start(); other.join();
  }
}
