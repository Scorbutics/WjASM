/**
 * Small methods, compiled in their caller's code, that use a null they got from a field, an argument, an assignment's
 * value, an array or a call, where `this` was a moment before: each has to throw, having done what comes before.
 */
public class JitProbeNull {
  static class Node {
    int val = 7, seen; Node next; long wide = 5; Node[] some = new Node[2]; volatile Node there;
    Node() {}
    Node(Node next) { this.next = next; some[0] = next; there = next; }
    Node next() { return next; }
    int nextVal() { return next.val; }
    int linked(Node n) { return (next = n).val; }
    long deep() { return next.next.wide; }
    void put(int v) { next.val = v; }
    void bump(int v) { val = v; next.val = v + 1; }
    int called() { return next.nextVal(); }
    int got() { return next().val; }
    int first() { return some[0].val; }
    int last(Node n) { return val + n.val; }
    int both(Node n) { return val + (seen++) + n.nextVal(); }
    int over(Node n) { return (val = 3) + (n == this ? this : n).val; }
    int read() { return there.val; }
    void chain(Node n) { next = there = n; there.val++; }
    int cast(Object o) { return ((Node) o).val; }
    int length() { return some.length + next.some.length; }
    boolean same(Node n) { return next.equals(n); }
    int fine() { return val + this.val + (this.seen = 2) + next().val; }
  }
  interface Use { long use(Node n); }
  static final Use[] USES = {
    n -> n.nextVal(), n -> n.linked(n.next), n -> n.deep(), n -> { n.put(3); return n.val; }, n -> { n.bump(9); return n.val; },
    n -> n.called(), n -> n.got(), n -> n.first(), n -> n.last(n.next), n -> n.both(n.next), n -> n.over(n.next), n -> n.read(),
    n -> { n.chain(n.next); return n.val; }, n -> n.cast(n.next), n -> n.length(), n -> n.same(n) ? 1 : 0, n -> n.fine()
  };
  static Node full() { return new Node(new Node(new Node(new Node()))); }
  static String of(Use u, Node n) {
    try { return "" + u.use(n); }
    catch (NullPointerException e) {
      StackTraceElement at = e.getStackTrace()[0];
      return "null in " + at.getMethodName() + ":" + at.getLineNumber() + " after " + (n == null ? "none" : n.val + " " + n.seen);
    }
  }
  public static void main(String[] args) {
    for (int k = 0; k < USES.length; k++) {
      Use u = USES[k];
      long sum = 0;
      for (int i = 0; i < 6000; i++) sum += u.use(full());
      Node none = new Node(), one = new Node(new Node());
      String a = of(u, none), b = of(u, one), c = of(u, null);
      System.out.println(k + ": " + sum + " | " + a + " | " + b + " | " + c.length());
    }
  }
}
