/** Jumps, loops and switches (bytecode_jit.cpp, "Control"), and references kept in wasm locals where paths meet (kept_). */
public class JitProbeControl {
  static final class Node { Node next; int v; Object o; Node(int v, Node next) { this.v = v; this.next = next; } }
  static Object sink; static int calls;
  static Object churn(int n) { Object last = null; for (int i = 0; i < n; i++) last = new int[64 + (i & 7)]; sink = last; calls++; return last; }

  static int dense(int k) { switch (k) { case -3: return 1; case -2: return 2; case -1: k += 7; case 0: return k; case 2: return 5; case 3: k++; break; case 5: k *= 3; break; default: k = -k; } return k * 10; }
  static int low(int k) { switch (k) { case Integer.MIN_VALUE: return 1; case Integer.MIN_VALUE + 1: return 2; case Integer.MIN_VALUE + 2: return 3; case Integer.MIN_VALUE + 4: return 4; case Integer.MIN_VALUE + 5: return 5; default: return 0; } }
  static int high(int k) { switch (k) { case Integer.MAX_VALUE: return 1; case Integer.MAX_VALUE - 1: return 2; case Integer.MAX_VALUE - 2: return 3; case Integer.MAX_VALUE - 3: return 4; default: return 0; } }
  static int sparse(int k) {
    switch (k) {
      case Integer.MIN_VALUE: return 1; case -1000000: return 2; case -77: return 3; case -1: return 4; case 0: return 5; case 9: return 6; case 100: k++; case 101: return k; case 5000: return 8;
      case 65536: return 9; case 1 << 20: return 10; case 1 << 30: return 11; case Integer.MAX_VALUE: return 12; default: return -1;
    }
  }
  static int rounds(int n) { // cases that go on with a loop, or leave it
    int t = 0;
    outer: for (int i = 0; i < n; i++) {
      for (int j = 0; ; j++) {
        switch ((i * 7 + j) % 11) { case 0: continue; case 1: t += 3; break; case 2: case 3: t ^= j; continue outer; case 4: if (j > 5) break outer; break; case 6: t++; default: t += i; }
        if (j > i % 5) break;
      }
      t += 100;
    }
    return t;
  }
  static String word(String s) { switch (s) { case "one": return "1"; case "two": return "2"; case "Aa": return "x"; case "BB": return "y"; case "three": return "3"; case "": return "e"; default: return "?"; } }

  static int first(int n) { do { n -= 3; } while (n > 0); return n; }  // a loop at the first bytecode
  static int tries(int n) { // handlers in loops and loops in handlers
    int t = 0;
    for (int i = 0; i < n; i++) {
      try { if (i % 3 == 0) throw new IllegalStateException(); for (int j = 0; j < 3; j++) { if (i % 5 == j) continue; t += j; } }
      catch (IllegalStateException e) { do { t += 7; } while (t % 4 != 0); }
      finally { t++; }
    }
    return t;
  }
  static int triple(int n) { int t = 0; for (int i = 0; i < n; i++) for (int j = i; j > 0; j -= 2) { int k = j; while (k > 1) { k >>= 1; if (k == 3) break; t += k; } if (t > 1 << 20) return t; } return t; }

  // Each reads its references again after a path that collected, or did not.
  static int joined(Node a, Node b, int k) {
    Node x = (k & 1) == 0 ? a : b, y = x.next;
    if ((k & 6) == 2) churn(40);
    int t = x.v + y.v;
    if ((k & 8) != 0) { y = a; if ((k & 16) != 0) churn(30); } else if ((k & 32) != 0) x = y;
    return t * 31 + x.v * 7 + y.v + (x.next == b ? 1 : 0) + (y == a ? 2 : 0);
  }
  static int walk(Node n, int k) { int t = 0; Node last = n; while (n != null) { if (n.v == k) churn(50); if ((n.v & 3) == 1) { n = n.next; continue; } t = t * 31 + n.v + last.v; last = n; n = n.next; } return t + last.v; }
  static Node made(Node n, int k) { Node r = new Node(k, n); r.o = (k & 3) == 0 ? churn(20) : n; r.next = new Node(k + 1, r.next); return r; }
  static int chosen(Object o, Node n, int k) { // references on the stack across a choice, a cast and a call
    Node m = made(n, k); Object[] a = {o, n, k > 5 ? (Object) made(m, k) : "s", (k & 1) == 0 ? churn(10) : m};
    Node c = (Node) a[(k & 1) == 0 ? 1 : 3];
    return c.v + m.next.v + (a[2] instanceof Node q ? q.next.v : -1) + (a[0] == o ? 1 : 0);
  }
  static int broken(Node n, int k) { try { Node x = k % 7 == 3 ? null : n; churn(k % 7 == 5 ? 30 : 0); return x.v + n.next.v; } catch (NullPointerException e) { churn(5); return -n.v; } }

  // The path that collected ends in an intrinsic's code, with no jump after it.
  static final java.util.zip.CRC32 CRC = new java.util.zip.CRC32(); static final byte[] B1 = new byte[40], B2 = new byte[40]; static volatile int vol; static long time;
  static Node held;
  static void moved() { churn(40); held.v += 5; }  // what still reads the old copy does not see it
  static int sine(Node x, boolean b, double d) { int t = x.v; if (b) { moved(); t += (int) (Math.sin(d) * 100); } return t + x.v; }
  static int clock(Node x, boolean b) { int t = x.v; if (b) { moved(); time = System.nanoTime(); } return t + x.v; }
  static int fence(Node x, boolean b) { int t = x.v; if (b) { moved(); java.lang.invoke.VarHandle.fullFence(); } return t + x.v; }
  static int equal(Node x, boolean b) { int t = x.v; boolean q = false; if (b) { moved(); q = java.util.Arrays.equals(B1, B2); } return t + x.v + (q ? 1 : 0); }
  static int crc(Node x, boolean b) { int t = x.v; if (b) { moved(); CRC.update(B1, 0, 40); } return t + x.v; }
  static int write(Node x, boolean b) { int t = x.v; if (b) { moved(); vol = t; } return t + x.v; }

  static void show(String name, long sum) { System.out.println(name + " " + Long.toHexString(sum)); }
  public static void main(String[] args) {
    int[] keys = {-1000001, -1000000, -999999, -78, -77, -76, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 99, 100, 101, 102, 4999, 5000, 5001, 65535, 65536, 1 << 20, (1 << 20) + 1, 1 << 30, 1 << 31, (1 << 31) + 1, (1 << 31) + 2, (1 << 31) + 3, (1 << 31) + 4, (1 << 31) + 5, (1 << 31) + 6, -5 + (1 << 31), Integer.MAX_VALUE - 4, Integer.MAX_VALUE - 5};
    String[] words = {"one", "two", "three", "Aa", "BB", "", "C#", "four"};
    for (int round = 0; round < 3; round++) {
      long a = 0, b = 0, c = 0, d = 0, e = 0;
      for (int i = 0; i < 6000; i++) { int k = keys[i % keys.length]; a = a * 31 + dense(k); b = b * 31 + low(k); c = c * 31 + high(k); d = d * 31 + sparse(k); e = e * 31 + word(words[i & 7]).hashCode(); }
      show("dense", a); show("low", b); show("high", c); show("sparse", d); show("word", e);
      a = b = c = d = 0;
      for (int i = 0; i < 2000; i++) { a = a * 31 + rounds(i % 50); b = b * 31 + first(i % 40); c = c * 31 + tries(i % 30); d = d * 31 + triple(i % 40); }
      show("rounds", a); show("first", b); show("tries", c); show("triple", d);
      Node list = null; for (int i = 0; i < 40; i++) list = new Node(i, list);
      a = b = c = d = 0;
      for (int i = 0; i < 6000; i++) { a = a * 31 + joined(list, list.next, i); if (i % 4 == 0) b = b * 31 + walk(list, i % 160); c = c * 31 + chosen(words, list, i % 11); d = d * 31 + broken(list, i); }
      long f = 0;
      for (int i = 0; i < 3000; i++) { Node n = held = new Node(i, null); boolean g = i % 3 == 0; f = f * 31 + sine(n, g, i); f = f * 31 + clock(n, g); f = f * 31 + fence(n, g); f = f * 31 + equal(n, g); f = f * 31 + crc(n, g); f = f * 31 + write(n, g); }
      show("intrinsics", f + CRC.getValue());
      show("joined", a); show("walk", b); show("chosen", c); show("broken", d);
    }
  }
}
