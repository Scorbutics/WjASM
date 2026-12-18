// Phase 1 bisection: after Snap.take(), do one more thing per step.
public class Steps {
  public static void main(String[] args) throws Exception {
    int steps = Integer.parseInt(args[0]);
    String pre = "built before";
    System.loadLibrary("snap");
    int r = Snap.take();
    System.out.println("1 restored=" + r);                     // string concat (indy), println
    if (steps < 2) return;
    System.out.println("2 " + pre.length());
    if (steps < 3) return;
    java.util.ArrayList<String> l = new java.util.ArrayList<>(); // already-loaded class
    l.add("x");
    System.out.println("3 " + l);
    if (steps < 4) return;
    java.util.concurrent.ConcurrentSkipListMap<String, Integer> m = new java.util.concurrent.ConcurrentSkipListMap<>(); // new class
    m.put("a", 1);
    System.out.println("4 " + m);
  }
}
