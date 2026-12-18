// Gate 1 of AOT.md: methods whose compiled code is written by hand (cpu/zero/aot_zero.cpp), to prove the
// plumbing before the compiler exists. Run with -Daot.off=true to time them interpreted.
public class AotProbe {
    static int trap = -1;          // fib(n) for n < 2 calls check(n), which throws when n == trap
    static volatile boolean stop;

    static int fib(int n) {
        if (n < 2) return check(n);
        return fib(n - 1) + fib(n - 2);
    }

    static int check(int n) {
        if (n == trap) throw new IllegalStateException("trap at " + n);
        if (n == park) parkHere();
        return n;
    }

    static long loop(int n) {
        long s = 0;
        for (int i = 0; i < n; i++) s += i ^ (i >>> 3);
        return s;
    }

    public static void main(String[] args) throws Exception {
        if (args.length > 0 && args[0].equals("snap")) { snap(); return; }
        // 1. results and speed
        for (int k = 0; k < 3; k++) {
            long t = System.nanoTime();
            int r = fib(25);
            long t2 = System.nanoTime();
            long l = loop(3_000_000);
            long t3 = System.nanoTime();
            System.out.println("fib(25)=" + r + " in " + (t2 - t) / 1_000_000 + " ms; loop=" + l + " in " + (t3 - t2) / 1_000_000 + " ms");
        }
        // 2. a GC from another thread while compiled code runs
        Thread gc = new Thread(() -> { while (!stop) { byte[][] junk = new byte[64][]; for (int i = 0; i < 64; i++) junk[i] = new byte[16384]; System.gc(); } });
        gc.start();
        long t = System.nanoTime();
        int r = 0;
        for (int k = 0; k < 4; k++) r += fib(22) + (int) loop(500_000);
        stop = true;
        gc.join();
        System.out.println("under GC: " + r + " in " + (System.nanoTime() - t) / 1_000_000 + " ms");
        // 3. an exception through compiled frames
        trap = 0;
        try { fib(6); System.out.println("no exception?!"); }
        catch (IllegalStateException e) {
            StackTraceElement[] st = e.getStackTrace();
            StringBuilder sb = new StringBuilder("exception: " + e.getMessage() + " via");
            for (int i = 0; i < Math.min(5, st.length); i++) sb.append(' ').append(st[i].getMethodName()).append(':').append(st[i].getLineNumber());
            System.out.println(sb);
        }
        trap = -1;
        System.out.println("after: fib(10)=" + fib(10));
    }

    // Gate 2, snapshot: a thread waits in check() under compiled fib frames while the snapshot is taken
    // (jvm-node.js live script: park, !snapshot; then after restore: release).
    static int park = -1;
    static boolean parked;
    static final Object LOCK = new Object();

    static void parkHere() {
        synchronized (LOCK) {
            parked = true;
            LOCK.notifyAll();
            while (park != -1) { try { LOCK.wait(); } catch (InterruptedException e) { throw new RuntimeException(e); } }
        }
    }

    static void snap() throws Exception {
        java.io.BufferedReader in = new java.io.BufferedReader(new java.io.InputStreamReader(System.in));
        in.readLine();  // park
        park = 1;
        int[] result = new int[1];
        Thread t = new Thread(() -> result[0] = fib(20), "under-compiled");
        t.start();
        synchronized (LOCK) { while (!parked) LOCK.wait(); }
        System.out.println("NRP {\"type\":\"parked\",\"seq\":1}");
        in.readLine();  // release
        synchronized (LOCK) { park = -1; LOCK.notifyAll(); }
        t.join();
        System.out.println("NRP {\"type\":\"released\",\"seq\":2,\"fib20\":" + result[0] + ",\"loop\":" + loop(3_000_000) + "}");
    }
}
