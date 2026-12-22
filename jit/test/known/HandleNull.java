import java.lang.invoke.*;
/**
 * Method handles of every kind on a null receiver: HotSpot throws a NullPointerException from all seven. In Zero,
 * JIT or not, a final or private method (linkToSpecial) ran with a null "this": "final: returned 3".
 * Branch jit/handle-null has the fix.      java HandleNull 3000
 */
public class HandleNull {
  interface I { int i(int k); }
  static class A implements I { int x = 7; int v(int k) { return x + k; } final int f(int k) { return k; } private int p(int k) { return k + 1; } public int i(int k) { return k + 2; } int me(int k) { return this == null ? -1 : 5; } }
  static class B extends A { int v(int k) { return 2; } static MethodHandle sup() throws Exception { return MethodHandles.lookup().findSpecial(A.class, "v", T, B.class); } }
  static final MethodType T = MethodType.methodType(int.class, int.class);
  static final class F { int f(int k) { return k; } }
  public static void main(String[] a) throws Throwable {
    MethodHandles.Lookup l = MethodHandles.lookup(), la = MethodHandles.privateLookupIn(A.class, l);
    String[] n = {"virtual", "final", "private", "interface", "finalclass", "special", "nullhandle"};
    MethodHandle[] h = {l.findVirtual(A.class, "v", T), l.findVirtual(A.class, "f", T), la.findVirtual(A.class, "p", T), l.findVirtual(I.class, "i", T), l.findVirtual(F.class, "f", T), B.sup(), null};
    int rounds = Integer.parseInt(a[0]);
    for (int j = 0; j < h.length; j++) {
      String s = "";
      for (int r = 0; r < rounds; r++) try {
        int v = switch (j) { case 3 -> (int) h[j].invokeExact((I) null, 3); case 4 -> (int) h[j].invokeExact((F) null, 3); case 5 -> (int) h[j].invokeExact((B) null, 3); default -> (int) h[j].invokeExact((A) null, 3); };
        s = "returned " + v;
      } catch (Throwable e) { s = e.getClass().getName(); }
      System.out.println(n[j] + ": " + s);
    }
    System.out.println("end");
  }
}
