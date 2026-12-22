/**
 * Known: messages of Zero's interpreter (bytecodeInterpreter.cpp, upstream's own), which compiled code repeats (aot_zero's throws).
 * HotSpot: "/ by zero | java.lang.String"; WjASM: "/ by long zero | ".
 */
public class Wording {
  static long div(long a, long b) { return a / b; }
  static void store(Object[] a, Object v) { a[0] = v; }
  public static void main(String[] a) {
    String last = "";
    for (int i = 0; i < 100; i++) {
      String s = "";
      try { div(1, 0); } catch (ArithmeticException e) { s = e.getMessage(); }
      try { store(new Integer[1], "x"); } catch (ArrayStoreException e) { s += " | " + e.getMessage(); }
      if (!s.equals(last)) System.out.println("from round " + i + ": " + s);
      last = s;
    }
  }
}
