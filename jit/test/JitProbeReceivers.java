import java.io.InputStream;
import java.util.*;
import java.util.function.*;

/**
 * Virtual and interface calls whose usual callee is compiled in their place (jit/hotspot/jit_receivers.inline.hpp): what
 * comes after it is another class, a null, an exception, a class loaded later or one unloaded. Run by jit/test/jvm.sh.
 */
public class JitProbeReceivers {
  public interface Op { int f(int k); default int twice(int k) { return f(k) * 2; } }
  static class Add implements Op { int n = 3; public int f(int k) { return n + k; } }
  static class Mul implements Op { public int f(int k) { return k * 5; } public int twice(int k) { return -k; } }
  static class Div implements Op { int by; Div(int by) { this.by = by; } public int f(int k) { return k / by; } }
  static class At implements Op { int[] a = {1, 2, 3}; public int f(int k) { return a[k]; } }
  static class Count implements Op { int n; Op next; public int f(int k) { n++; return next == null ? n : next.f(k); } }
  static class Late extends Add { static { System.out.println("Late is initialised"); } public int f(int k) { return super.f(k) ^ 64; } }
  static abstract class Shape { abstract double area(); double both(Shape o) { return area() + o.area(); } public String toString() { return "shape " + area(); } }
  static class Square extends Shape { double s = 2; double area() { return s * s; } }
  static class Circle extends Shape { double r = 1; double area() { return r * r * 3; } public int hashCode() { return 5; } }
  /** Loaded again by loaders of its own, that are then dropped. */
  public static class Guest implements Op { public static int id; public int f(int k) { return id * 1000 + k; } }

  static int call(Op o, int k) { return o.f(k); }
  static int calls(Op o, int n) { int t = 0; for (int i = 0; i < n; i++) t = t * 7 + call(o, i % 3) + o.twice(1); return t; }
  static double area(Shape a, Shape b) { return a.area() + a.both(b); }
  static int object(Object a, Object b) { return (a.equals(b) ? 1 : 0) + a.hashCode() * 2 + a.toString().length(); }
  static String said(Supplier<Object> s) {
    try { return "" + s.get(); } catch (RuntimeException e) {
      StringBuilder b = new StringBuilder(e.getClass().getSimpleName());
      for (StackTraceElement x : e.getStackTrace()) if (x.getClassName().startsWith("JitProbeReceivers") && !x.getMethodName().contains("lambda") && !x.getMethodName().matches("said|main")) b.append(' ').append(x.getMethodName()).append(':').append(x.getLineNumber());
      return b.toString();
    }
  }
  static void say(String what, Object o) { System.out.println(what + " " + o); }

  static class Mine extends ClassLoader {
    final byte[] b;
    Mine(byte[] b) { super(JitProbeReceivers.class.getClassLoader()); this.b = b; }
    Class<?> guest() { return defineClass("JitProbeReceivers$Guest", b, 0, b.length); }
  }
  static int visit(Op o, int k) { return o.f(k) + 1; }  // meets nothing but guests: each generation is all there is
  static int guest(Op o, int n) { int t = 0; for (int i = 0; i < n; i++) t = t * 7 + visit(o, i % 3); return t; }
  static int guests(byte[] b, int id) throws Exception {
    Class<?> c = new Mine(b).guest();
    c.getField("id").setInt(null, id);
    return guest((Op) c.getConstructor().newInstance(), id < 3 ? 1 : 6000);  // compiled for one whose address the next ones get
  }

  public static void main(String[] args) throws Exception {
    Op add = new Add(), mul = new Mul();
    say("one class", calls(add, 5000));
    say("another", calls(mul, 5000) + " " + calls(add, 50));
    say("null", said(() -> call(null, 1)) + ", " + said(() -> calls(null, 1)));
    say("late", calls(new Late(), 3000));
    // Exceptions of the method compiled in place: they come from the ordinary call.
    Op div = new Div(3), zero = new Div(0), at = new At();
    IntFunction<String> d = i -> said(() -> div.f(i)), z = i -> said(() -> zero.f(i)), a = i -> said(() -> at.f(i % 3)), out = i -> said(() -> at.f(3 + i));
    int h = 0;
    for (int i = 0; i < 2000; i++) h = h * 31 + d.apply(i).hashCode() + a.apply(i).hashCode();
    say("thrown", h + " " + z.apply(4) + ", " + out.apply(1));
    Count c = new Count(), e = new Count(); c.next = e;
    int t = 0;
    for (int i = 0; i < 3000; i++) t += call(c, i);
    e.next = at;  // the counts have moved once when the last one throws
    say("counted once", t + " " + said(() -> call(c, 9)) + " " + c.n + " " + e.n);
    Shape s = new Square(), r = new Circle(); double x = 0;
    for (int i = 0; i < 4000; i++) x += area(s, i < 3000 ? s : r) + area(i < 3500 ? s : r, r);
    say("abstract", x);
    long o = 0;
    for (int i = 0; i < 4000; i++) o = o * 3 + object(i < 3000 ? "a" + (i & 7) : i < 3500 ? (Object) i : List.of(i), i < 3900 ? "a1" : i);
    say("of Object", o + " " + said(() -> object(null, 1)));
    // Collections and lambdas: the JDK's own calls.
    Map<Object, Integer> m = new HashMap<>(); int sum = 0;
    for (int i = 0; i < 300; i++) { m.put(i, i); m.put("k" + i, -i); m.put((long) i, 2 * i); }
    for (int n = 0; n < 6000; n++) sum = sum * 3 + m.get(n < 3000 ? (Object) (n % 300) : n < 4500 ? "k" + n % 300 : (Object) (long) (n % 300));
    say("map", sum + " " + m.get(null));
    IntUnaryOperator[] f = {k -> k + 1, k -> k ^ args.length, Integer::reverse, k -> 7 / k};
    for (int n = 0; n < 6000; n++) sum = f[n < 4000 ? 0 : n % 3].applyAsInt(sum);
    int was = sum;
    say("lambdas", sum + " " + said(() -> f[3].applyAsInt(was - was)));
    for (int n = 0; n < 500; n++) for (int v : n < 300 ? List.of(1, 2, 3) : n < 400 ? new ArrayList<>(List.of(4, n)) : (Collection<Integer>) new ArrayDeque<>(List.of(n))) sum = sum * 5 + v;
    say("iterators", sum + " " + said(() -> { List<Integer> l = new ArrayList<>(List.of(1, 2, 3)); for (int v : l) l.add(v); return l; }));
    // Classes that come and go, in calls that have met one before: nothing may be left of it.
    byte[] b;
    try (InputStream in = JitProbeReceivers.class.getResourceAsStream("JitProbeReceivers$Guest.class")) { b = in.readAllBytes(); }
    StringBuilder all = new StringBuilder();
    for (int i = 1; i <= 24; i++) { all.append(' ').append(guests(b, i)); if (i > 1) System.gc(); }
    say("unloaded", all);
    // From several threads at once, each with its own class, in the same calls.
    int[] got = new int[4]; Thread[] th = new Thread[4]; Op[] ops = {add, mul, new Late(), div};
    for (int i = 0; i < 4; i++) { int k = i; th[k] = new Thread(() -> { for (int n = 0; n < 40; n++) got[k] = got[k] * 3 + calls(ops[k], 300); }); th[k].start(); }
    for (Thread q : th) q.join();
    say("threads", Arrays.toString(got));
  }
}
