package nativelib;

/**
 * nativelib/c/test's C++ library from Java: its report (compare with the arm64 one), and C++ exceptions that
 * native methods turn into Java ones, from several threads.
 */
public class CxxTest {
    static native String report();

    /** Throws a std::exception depth frames down, catches it and throws IllegalStateException(what + depth). */
    static native void fail(int depth);

    public static void main(String[] args) throws Exception {
        System.loadLibrary("cxxtest");
        System.out.print(report());
        int[] good = new int[4];
        Thread[] ts = new Thread[good.length];
        for (int t = 0; t < ts.length; t++) {
            int id = t;
            ts[t] = new Thread(() -> {
                for (int i = 0; i < 500; i++) {
                    try {
                        fail(i % 20);
                    } catch (IllegalStateException e) {
                        if (e.getMessage().equals("vector " + i % 20)) good[id]++;
                    }
                }
            });
            ts[t].start();
        }
        int sum = 0;
        for (int t = 0; t < ts.length; t++) {
            ts[t].join();
            sum += good[t];
        }
        System.out.println("java exceptions " + sum + " of " + 500 * ts.length);
    }
}
