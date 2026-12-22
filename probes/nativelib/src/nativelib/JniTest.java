package nativelib;

/** libjnitest.so (sowasm's test/jni; nativelib/jvm/test-jni.sh): native methods of every kind of signature. The output is the same on any JVM. */
public class JniTest {
    static native boolean not(boolean v);
    static native byte neg8(byte v);
    static native short neg16(short v);
    static native char inc16(char v);
    static native int neg32(int v);
    static native long neg64(long v);
    static native float half(float v);
    static native double halfd(double v);
    static native Object same(Object v);
    static native void count();
    static native int counted();
    static native String many(boolean z, byte b, float f0, short s, double d0, char ch, int i, long j, Object o, float f1, byte b2,
        double d1, double d2, float f2, double d3, double d4, short s2, double d5, float f3, long j2, Object o2, int i2);
    static native long round(long v);
    static native void missing();
    native long onThread(long v);
    native int dep();

    static long twice(long v) { return 2 * v; }

    public static void main(String[] args) throws Exception {
        // These threads run before the library is there, and call it after.
        final Object go = new Object();
        final boolean[] loaded = {false};
        final int[] counts = new int[6];
        Thread[] early = new Thread[counts.length];
        for (int t = 0; t < early.length; t++) {
            final int id = t;
            early[t] = new Thread(() -> {
                synchronized (go) {
                    while (!loaded[0]) try { go.wait(); } catch (InterruptedException e) { return; }
                }
                for (int i = 0; i < 1000 + id; i++) count();
                counts[id] = counted();
            });
            early[t].start();
        }
        System.loadLibrary("jnitest");
        synchronized (go) { loaded[0] = true; go.notifyAll(); }
        System.out.println(not(true) + " " + not(false) + " " + neg8((byte) 100) + " " + neg8((byte) -128) + " " + neg16((short) -300)
            + " " + (int) inc16('\uffff') + " " + (int) inc16('a') + " " + neg32(Integer.MAX_VALUE) + " " + neg64(Long.MAX_VALUE)
            + " " + half(5f) + " " + halfd(1e300));
        Object o = new Object();
        System.out.println((same(o) == o) + " " + same(null));
        System.out.println(many(true, (byte) -1, 1.5f, (short) -2, 2.5, '\uffff', -3, Long.MIN_VALUE, "four", 3.5f, (byte) -5,
            4.5, 5.5, 6.5f, 7.5, 8.5, (short) -6, 9.5, 10.5f, -7L, "eight678", -9));
        System.out.println(round(21) + " " + new JniTest().onThread(8) + " " + new JniTest().dep());
        for (Thread t : early) t.join();
        System.out.println(java.util.Arrays.toString(counts) + " " + counted());
        try { missing(); } catch (UnsatisfiedLinkError e) { System.out.println("missing: UnsatisfiedLinkError"); }
        try { System.loadLibrary("nowhere"); } catch (UnsatisfiedLinkError e) { System.out.println("nowhere: UnsatisfiedLinkError"); }
        if (args.length > 0) {
            long n = Long.parseLong(args[0]), t0 = System.nanoTime();
            for (long i = 0; i < n; i++) neg32((int) i);
            System.err.println("a native call: " + (System.nanoTime() - t0) / n + " ns");
        }
    }
}
