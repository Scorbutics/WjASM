package nativelib;

import android.content.res.AssetManager;
import android.view.Surface;

/** libandroid and JNI as an app's C code uses them (ndktest.c): every line must begin with "ok". */
public class NdkTest {
    static native String run(AssetManager am, Surface surface);

    final String name;
    final double sum;
    public NdkTest(String name, long a, double b) { this.name = name; sum = a + b; }
    public String mix(boolean z, byte b, char c, short s, int i, long j, float f, double d, String str, int[] array, float g, int last) {
        return name + " " + z + " " + b + " " + c + " " + s + " " + i + " " + j + " " + f + " " + d + " " + str + " " + array.length + " " + g + " " + last + " " + sum;
    }
    public static long add(int a, long b) { return a + b; }
    public static float half(float f) { return f / 2; }
    public static void fail(String why) { throw new IllegalStateException(why); }
    public static String threadName() { return Thread.currentThread().getName(); }

    public static void main(String[] args) {
        if (args.length > 0) System.load(args[0]); else System.loadLibrary("ndktest");
        AssetManager am = new AssetManager();
        byte[] text = new byte[1000];
        for (int i = 0; i < text.length; i++) text[i] = (byte) (i * 7);
        am.files.put("data/a.bin", text);
        am.files.put("data/b.txt", "hello".getBytes());
        am.files.put("empty", new byte[0]);
        Surface s = new Surface();
        System.out.print(run(am, s));
        // The library wrote red = x, green = y, blue = 7, R first; the stand-in says Bitmaps are B first.
        boolean right = s.posts == 1 && s.last.length == 64 * 48 * 4;
        for (int y = 0, p = 0; right && y < 48; y++)
            for (int x = 0; x < 64; x++, p += 4)
                right &= s.last[p] == 7 && s.last[p + 1] == y && s.last[p + 2] == x && s.last[p + 3] == -1;
        System.out.println((right ? "ok   " : "FAIL ") + "the picture posted");
        System.exit(0);
    }
}
