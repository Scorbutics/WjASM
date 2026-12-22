package nativelib;

/**
 * libjnitest.so's native methods (JniTest) called from hot Java code by several threads, while the JVM's JIT and sowasm's both
 * still add functions to the same table. With the argument "snap" a snapshot is taken between the two halves, threads parked in
 * compiled code; the output is the same with and without, and on any JVM (HotSpot: -XX:-OmitStackTraceInFastThrow; nativelib/jvm/test-jni.sh).
 */
public class JniMix {
    interface Step { long of(long v); }
    // Natives inside inlined, virtual, synchronized and recursive code, and exceptions past them.
    static long calc(long v, int i) { return JniTest.neg64(v) * 31 + JniTest.neg32(i) + JniTest.inc16((char) i) + JniTest.neg8((byte) i); }
    static synchronized long locked(long v) { return JniTest.round(v & 0xffff) + JniTest.neg16((short) v); }
    static long down(int n, long v) { return n == 0 ? JniTest.neg64(v) : down(n - 1, v + n) + (JniTest.not((n & 1) == 0) ? 1 : 2); }
    static long thrown(long v) {
        try {
            Object o = JniTest.same((v & 7) == 0 ? null : Long.valueOf(v));
            return o.hashCode() + (long) JniTest.halfd(v & 1023);
        } catch (NullPointerException e) { return e.getStackTrace()[0].getMethodName().length(); }
    }
    static final Step[] STEPS = {
        v -> calc(v, (int) v), JniMix::locked, v -> down((int) (v & 15), v), JniMix::thrown,
        v -> JniTest.many((v & 1) == 0, (byte) v, 1.5f, (short) v, 2.5, 'c', (int) v, v, "four", 3.5f, (byte) -5, 4.5, 5.5, 6.5f, 7.5, 8.5,
            (short) -6, 9.5, 10.5f, -v, "eight678", -9).hashCode(),
    };
    static long half(int id, int from, int to, long sum) {
        for (int i = from; i < to; i++) {
            Step s = STEPS[(i + id) % (i % 64 == 0 ? STEPS.length : 4)];
            sum = sum * 1099511628211L + s.of(sum ^ i);
            if (i % 256 == 0) sum += new long[(i & 4095) + 1].length + String.valueOf(sum).hashCode();
        }
        return sum;
    }

    static final Object GATE = new Object();
    static int waiting;
    static boolean open;

    public static void main(String[] args) throws Exception {
        Thread.setDefaultUncaughtExceptionHandler((t, e) -> { e.printStackTrace(); Runtime.getRuntime().halt(1); });
        System.loadLibrary("jnitest");
        int threads = 4, n = 12000;
        long[] sums = new long[threads];
        Thread[] all = new Thread[threads];
        for (int t = 0; t < threads; t++) {
            int id = t;
            all[t] = new Thread(() -> {
                long sum = half(id, 0, n, id);
                synchronized (GATE) {
                    waiting++;
                    GATE.notifyAll();
                    while (!open) try { GATE.wait(); } catch (InterruptedException e) { return; }
                }
                sums[id] = half(id, n, 2 * n, sum);
            });
            all[t].start();
        }
        synchronized (GATE) { while (waiting < threads) GATE.wait(); }
        if (args.length > 0) {
            System.loadLibrary("snap");
            java.lang.reflect.Method take = Class.forName("Snap").getDeclaredMethod("take");
            take.setAccessible(true);
            System.err.println("Snap.take() = " + take.invoke(null));
        }
        synchronized (GATE) { open = true; GATE.notifyAll(); }
        // A thread of after the snapshot, which has no function of the library yet.
        long[] late = new long[1];
        Thread l = new Thread(() -> late[0] = half(9, 0, 3000, 9));
        l.start();
        for (int t = 0; t < threads; t++) { all[t].join(); System.out.println("thread " + t + ": " + sums[t]); }
        l.join();
        System.out.println("late: " + late[0] + ", on a thread of the library's: " + new JniTest().onThread(21));
        System.exit(0);
    }
}
