// Step 3 of AOT.md: the compiler's correctness test. Every method of this file is compiled; main prints
// one line per test, which must be identical on the native JDK, interpreted (-Daot.off=true) and compiled.
import java.util.*;
import java.util.function.*;

public class AotTest {
    interface Shape { double area(); default String kind() { return "shape"; } }
    static abstract class Base implements Shape {
        int id; long big; static int created;
        Base(int id) { this.id = id; this.big = (long) id << 33; created++; }
        abstract int sides();
        public String toString() { return kind() + id; }
    }
    static final class Square extends Base {
        final double s;
        Square(int id, double s) { super(id); this.s = s; }
        int sides() { return 4; }
        public double area() { return s * s; }
        public String kind() { return "square"; }
    }
    static class Tri extends Base {
        double b, h;
        Tri(int id, double b, double h) { super(id); this.b = b; this.h = h; }
        int sides() { return 3; }
        public double area() { return b * h / 2; }
    }
    static class Fields {
        boolean z; byte b; char c; short s; int i; long j; float f; double d; Object o;
        volatile int vi; volatile long vj; volatile Object vo;
        static boolean sz; static byte sb; static char sc; static short ss; static int si; static long sj;
        static float sf; static double sd; static Object so; static volatile long svj;
    }

    // Inlining (step 3): small leaf callees, and every way an inlined body must fall back to the real call.
    static class Pt {
        void checkedSet(int v) { if (v < 0) throw new IllegalArgumentException("neg " + v); x = v; }
        int x, y; long w; boolean on; Object tag; Pt next; int[] arr;
        Pt(int x, int y) { this.x = x; this.y = y; }
        int x() { return x; }
        long w() { return w; }
        boolean on() { return on; }
        Object tag() { return tag; }
        void setX(int v) { x = v; }
        void setOn(boolean v) { on = v; }
        int nextX() { return next.x; }                      // null next: the callee throws the NPE
        int max() { return x > y ? x : y; }
        int arrLen() { return arr.length; }                 // null arr: NPE from the callee
        void lenThenStore(int[] a) { this.x = a.length; }   // the failure comes before the store: inlined
        void storeThenLen(int[] a) { this.y = 1; this.x = a.length; }  // refused: could fail after a store
        int kind() { return 1; }
    }
    static class Pt3 extends Pt { Pt3(int x, int y) { super(x, y); } int kind() { return 3; } int x() { return x * 10; } }
    static class Fin { int v; Fin(int v) { this.v = v; } @SuppressWarnings("removal") protected void finalize() { } }
    static class Lazy { static int hits; static final long BASE = System.nanoTime() > 0 ? 40 : 0; static long base() { return BASE; } static void hit() { hits++; } }
    static int quot(int a, int b) { return a / b; }
    static long lrem(long a, long b) { return a % b; }
    static int at(int[] a, int i) { return a[i]; }
    static char ch(char[] a, int i) { return a[i]; }
    static int cmp(long a, long b) { return a < b ? -1 : a == b ? 0 : 1; }
    static int shifts(int a, int n) { return (a << n) ^ (a >> n) ^ (a >>> n); }
    static String caught(Runnable r) {
        try { r.run(); return "none"; } catch (RuntimeException e) { return e.getClass().getSimpleName() + ":" + e.getMessage(); }
    }
    static String inlining() {
        StringBuilder b = new StringBuilder();
        Pt p = new Pt(3, 9), q = new Pt3(5, 2);
        p.w = 1L << 40; p.tag = "t"; p.next = q;
        b.append(p.x()).append(',').append(p.w()).append(',').append(p.on()).append(',').append(p.tag()).append(',').append(p.max());
        p.setX(11); p.setOn(true);
        b.append(',').append(p.x).append(',').append(p.on).append(',').append(p.nextX()).append(',').append(q.max());
        Pt[] both = { p, q, p, q };
        for (Pt x : both) b.append(',').append(x.kind()).append(':').append(x.x());   // one call site, two targets
        b.append(',').append(caught(() -> new Pt(1, 2).nextX()));
        b.append(',').append(caught(() -> new Pt(1, 2).arrLen()));
        b.append(',').append(caught(() -> quot(7, 0))).append(',').append(quot(7, 2)).append(',').append(quot(Integer.MIN_VALUE, -1));
        b.append(',').append(caught(() -> lrem(7, 0))).append(',').append(lrem(-7, 3));
        b.append(',').append(caught(() -> at(new int[2], 2))).append(',').append(caught(() -> at(null, 0))).append(',').append(at(new int[] { 4, 5 }, 1));
        b.append(',').append((int) ch("hey".toCharArray(), 1));
        Pt r = new Pt(0, 0);
        b.append(',').append(caught(() -> r.lenThenStore(null))).append(',').append(r.x);
        r.lenThenStore(new int[6]); b.append(',').append(r.x);
        b.append(',').append(caught(() -> r.storeThenLen(null))).append(',').append(r.x).append(':').append(r.y);
        b.append(',').append(new Fin(8).v).append(',').append(Lazy.base());
        for (int k = 0; k < 3; k++) Lazy.hit();
        b.append(',').append(Lazy.hits).append(',').append(cmp(1, 2)).append(cmp(2, 2)).append(cmp(3, 2)).append(',').append(shifts(-12345, 7));
        // guarded leaves: the throwing path goes through the real call
        b.append(',').append(caught(() -> nn(null))).append(',').append(nn("ok"));
        b.append(',').append(caught(() -> idx(5, 3))).append(',').append(idx(2, 3)).append(',').append(caught(() -> idx(-1, 3)));
        b.append(',').append(caught(() -> r.checkedSet(-4))).append(',').append(r.x);
        r.checkedSet(6); b.append(',').append(r.x);
        return b.toString();
    }
    static Object nn(Object o) { if (o == null) throw new NullPointerException("nn"); return o; }
    static int idx(int i, int n) { if (i < 0 || i >= n) throw new IndexOutOfBoundsException("idx " + i); return i; }
    static long inlineLoop(int n) {
        Pt[] ps = new Pt[64];
        for (int i = 0; i < ps.length; i++) ps[i] = (i & 3) == 0 ? new Pt3(i, -i) : new Pt(i, i * 2);
        long s = 0;
        for (int k = 0; k < n; k++) for (Pt p : ps) { s += p.x() + p.max() + p.kind(); p.setX(p.x + 1); }
        return s;
    }

    static StringBuilder out = new StringBuilder();
    static void p(String name, Object v) { System.out.println(name + " = " + v); }

    // arithmetic, with the edges Java defines
    static long ints(int a, int b) {
        long r = 0;
        r = r * 31 + (a + b); r = r * 31 + (a - b); r = r * 31 + (a * b);
        r = r * 31 + (b != 0 ? a / b : 7); r = r * 31 + (b != 0 ? a % b : 7);
        r = r * 31 + (a << b); r = r * 31 + (a >> b); r = r * 31 + (a >>> b);
        r = r * 31 + (a & b) + (a | b) + (a ^ b) + (-a) + (~a);
        r = r * 31 + (byte) a + (char) a + (short) a;
        return r;
    }
    static long longs(long a, long b) {
        long r = 0;
        r = r * 31 + (a + b); r = r * 31 + (a - b); r = r * 31 + (a * b);
        r = r * 31 + (b != 0 ? a / b : 7); r = r * 31 + (b != 0 ? a % b : 7);
        r = r * 31 + (a << b); r = r * 31 + (a >> b); r = r * 31 + (a >>> b);
        r = r * 31 + (a & b) + (a | b) + (a ^ b) + (-a);
        r = r * 31 + Long.compare(a, b) + (a < b ? 1 : 0) + (int) a + (int) (a >>> 32);
        return r;
    }
    static String floats(float x, float y, double u, double v) {
        float a = x + y, b = x - y, c = x * y, d = x / y, e = x % y, f = -x;
        double g = u + v, h = u - v, i = u * v, j = u / v, k = u % v, l = -u;
        int ci = (x < y ? 1 : 0) + (x > y ? 2 : 0) + (x == y ? 4 : 0) + (u < v ? 8 : 0) + (u > v ? 16 : 0) + (u <= v ? 32 : 0);
        return a + "," + b + "," + c + "," + d + "," + e + "," + f + "," + g + "," + h + "," + i + "," + j + "," + k + "," + l + ","
            + ci + "," + (int) x + "," + (long) x + "," + (int) u + "," + (long) u + "," + (float) u + "," + (double) x + "," + (float) 123456789L
            + "," + (double) Long.MIN_VALUE + "," + (float) 7 + "," + (double) -7;
    }
    static String divZero() {
        StringBuilder sb = new StringBuilder();
        int z = 0; long lz = 0;
        try { sb.append(5 / z); } catch (ArithmeticException e) { sb.append(e.getMessage()).append(';'); }
        try { sb.append(5 % z); } catch (ArithmeticException e) { sb.append(e.getMessage()).append(';'); }
        try { sb.append(5L / lz); } catch (ArithmeticException e) { sb.append(e.getMessage()).append(';'); }
        try { sb.append(5L % lz); } catch (ArithmeticException e) { sb.append(e.getMessage()).append(';'); }
        sb.append(Integer.MIN_VALUE / -1).append(';').append(Integer.MIN_VALUE % -1).append(';');
        sb.append(Long.MIN_VALUE / -1).append(';').append(Long.MIN_VALUE % -1);
        return sb.toString();
    }

    // arrays of every type, and their exceptions
    static long arrays(int n) {
        boolean[] z = new boolean[n]; byte[] b = new byte[n]; char[] c = new char[n]; short[] s = new short[n];
        int[] i = new int[n]; long[] j = new long[n]; float[] f = new float[n]; double[] d = new double[n]; String[] o = new String[n];
        for (int k = 0; k < n; k++) {
            z[k] = (k & 1) == 0; b[k] = (byte) (k * 37); c[k] = (char) (k * 1000); s[k] = (short) (k * 3000);
            i[k] = k * k; j[k] = (long) k << 40; f[k] = k / 3f; d[k] = k / 7.0; o[k] = "x" + k;
            j[k] += i[k]; i[k] *= 3; d[k] -= 1;  // dup2 forms
        }
        long r = 0;
        for (int k = 0; k < n; k++) {
            r = r * 7 + (z[k] ? 1 : 0) + b[k] + c[k] + s[k] + i[k] + j[k] + (long) (f[k] * 100) + (long) (d[k] * 100) + o[k].length();
        }
        return r + z.length + o.length;
    }
    static String arrayErrors() {
        StringBuilder sb = new StringBuilder();
        int[] a = new int[3]; int[] nul = null; Object[] objs = new String[2];
        try { a[3] = 1; } catch (ArrayIndexOutOfBoundsException e) { sb.append(e.getMessage()).append(';'); }
        try { sb.append(a[-1]); } catch (ArrayIndexOutOfBoundsException e) { sb.append(e.getMessage()).append(';'); }
        try { sb.append(nul[0]); } catch (NullPointerException e) { sb.append("npe;"); }
        try { sb.append(nul.length); } catch (NullPointerException e) { sb.append("npe-len;"); }
        try { objs[0] = Integer.valueOf(1); } catch (ArrayStoreException e) { sb.append("ase ").append(e.getMessage()).append(';'); }
        try { sb.append(new int[-1].length); } catch (NegativeArraySizeException e) { sb.append("nase ").append(e.getMessage()).append(';'); }
        int[][] m = new int[3][4];  // multianewarray: bails out
        m[2][3] = 9;
        sb.append(m[2][3] + m.length + m[0].length);
        return sb.toString();
    }

    // objects, fields, calls
    static String objects() {
        List<Shape> l = new ArrayList<>();
        for (int k = 0; k < 6; k++) l.add(k % 2 == 0 ? new Square(k, k + 0.5) : new Tri(k, k, 2));
        double a = 0; int sides = 0; StringBuilder sb = new StringBuilder();
        for (Shape sh : l) {
            a += sh.area();
            if (sh instanceof Base bs) { sides += bs.sides(); sb.append(bs).append(' ').append(bs.big).append(' '); }
            sb.append(sh.kind()).append(';');
        }
        Object o = l.get(1);
        try { Square q = (Square) o; sb.append(q.s); } catch (ClassCastException e) { sb.append("cce ").append(e.getMessage() != null); }
        return a + " " + sides + " " + Base.created + " " + sb;
    }
    static String fields() {
        Fields x = new Fields();
        x.z = true; x.b = (byte) 200; x.c = 'Z'; x.s = (short) 40000; x.i = -5; x.j = 1L << 50; x.f = 1.5f; x.d = 2.25; x.o = "o";
        x.vi = 7; x.vj = -1L; x.vo = x;
        Fields.sz = true; Fields.sb = -3; Fields.sc = 'c'; Fields.ss = -2; Fields.si = 11; Fields.sj = 12; Fields.sf = 0.5f; Fields.sd = 0.25;
        Fields.so = "so"; Fields.svj = 99;
        x.i += x.b; x.j <<= 2; Fields.sj += x.vj; Fields.si++;
        Fields nul = null;
        String npe;
        try { npe = "" + nul.i; } catch (NullPointerException e) { npe = "npe"; }
        return x.z + " " + x.b + " " + x.c + " " + x.s + " " + x.i + " " + x.j + " " + x.f + " " + x.d + " " + x.o + " " + x.vi + " " + x.vj + " " + (x.vo == x)
            + " " + Fields.sz + Fields.sb + Fields.sc + Fields.ss + Fields.si + Fields.sj + Fields.sf + Fields.sd + Fields.so + Fields.svj + " " + npe;
    }

    // control flow: switches, nested try/finally, exceptions through frames
    static int sw(int k) {
        switch (k) { case 0: return 10; case 1: case 2: return 20; case 5: return 50; default: break; }
        switch (k * 1000) { case -7000: return -7; case 3000: return 3; case 1000000: return 1000; default: return k; }
    }
    static String strSwitch(String s) {
        return switch (s) { case "alpha" -> "A"; case "beta" -> "B"; default -> "?" + s.length(); };
    }
    static int depth(int n) { if (n == 0) throw new IllegalStateException("bottom"); return depth(n - 1) + 1; }
    static String tryFinally(int n) {
        StringBuilder sb = new StringBuilder();
        for (int k = 0; k < n; k++) {
            try {
                try {
                    if (k % 3 == 0) depth(k + 2);
                    if (k % 3 == 1) throw new RuntimeException("r" + k);
                    sb.append("ok").append(k);
                } finally {
                    sb.append("f").append(k);
                }
            } catch (IllegalStateException e) {
                sb.append("ise:").append(e.getStackTrace()[0].getMethodName()).append(e.getStackTrace().length > 3);
            } catch (RuntimeException e) {
                sb.append(e.getMessage());
            }
            sb.append(';');
        }
        return sb.toString();
    }
    static String uncaught() {
        try { depth(3); return "no"; } catch (IllegalStateException e) {
            StackTraceElement[] st = e.getStackTrace();
            return e.getMessage() + " " + st[0].getMethodName() + " " + st[1].getMethodName() + " " + st[4].getMethodName();
        }
    }

    // bail-outs: monitors, lambdas, and GC with oops in locals
    static final Object LOCK = new Object();
    static int counter;
    static synchronized int syncMethod(int k) { return k + 1; }  // rejected: stays interpreted
    static int syncBlock(int n) {
        for (int k = 0; k < n; k++) { synchronized (LOCK) { counter += k; } }
        return counter;
    }
    static int lambdas(int n) {
        IntUnaryOperator f = x -> x * 3 + n;
        Supplier<String> s = () -> "s" + n;
        int r = 0;
        for (int k = 0; k < n; k++) r += f.applyAsInt(k);
        return r + s.get().length() + syncMethod(n);
    }
    static long gcLocals(int rounds) {
        Object keep = new int[] { 42 };
        String str = "keep";
        long sum = 0;
        for (int k = 0; k < rounds; k++) {
            byte[] junk = new byte[1 << 16];
            junk[k % junk.length] = (byte) k;
            if (k % 50 == 0) System.gc();
            List<Integer> l = new ArrayList<>();
            for (int i = 0; i < 20; i++) l.add(i * k);
            sum += l.get(19) + junk[k % junk.length] + ((int[]) keep)[0] + str.length();
        }
        return sum;
    }
    static String strings() {
        String a = "abc", b = new String("abc");
        Class<?> c = AotTest.class, d = int[].class;
        return (a == "abc") + " " + (a == b) + " " + a.equals(b) + " " + c.getSimpleName() + " " + d.getSimpleName() + " " + "x".repeat(3) + " " + String.valueOf((Object) null);
    }
    static long hashLoop(int n) {
        long h = 0;
        for (int k = 0; k < n; k++) {
            String s = "k" + (k % 97);
            h = h * 31 + s.hashCode() + s.charAt(s.length() - 1);
            if ((k & 1023) == 0) h ^= Objects.hash(k, s);
        }
        return h;
    }

    public static void main(String[] args) {
        p("ints", ints(7, 3) + ints(-7, 3) + ints(Integer.MIN_VALUE, -1) + ints(123456789, 35) + ints(-1, 0));
        p("longs", longs(7, 3) + longs(-7, 3) + longs(Long.MIN_VALUE, -1) + longs(123456789012345L, 70) + longs(-1, 0));
        p("floats1", floats(7.5f, 2f, 7.5, 2));
        p("floats2", floats(Float.NaN, 0f, Double.POSITIVE_INFINITY, 0));
        p("floats3", floats(-1e30f, 3e-30f, -1e300, Double.NaN));
        p("divZero", divZero());
        p("arrays", arrays(50));
        p("arrayErrors", arrayErrors());
        p("objects", objects());
        p("fields", fields());
        p("sw", sw(0) + "," + sw(2) + "," + sw(5) + "," + sw(-7) + "," + sw(3) + "," + sw(1000) + "," + sw(9));
        p("strSwitch", strSwitch("alpha") + strSwitch("beta") + strSwitch("gamma"));
        p("tryFinally", tryFinally(7));
        p("uncaught", uncaught());
        p("syncBlock", syncBlock(100));
        p("lambdas", lambdas(10));
        p("gcLocals", gcLocals(300));
        p("strings", strings());
        p("hashLoop", hashLoop(20000));
        p("inlining", inlining());
        p("inlineLoop", inlineLoop(300));
        long t = System.nanoTime();
        long h = 0;
        for (int k = 0; k < 5; k++) h += hashLoop(20000) + arrays(200) + gcLocals(50) + inlineLoop(400);
        System.out.println("bench " + h + " in " + (System.nanoTime() - t) / 1_000_000 + " ms");
    }
}
