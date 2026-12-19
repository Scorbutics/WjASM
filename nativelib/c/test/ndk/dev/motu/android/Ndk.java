package dev.motu.android;

import android.content.res.AssetManager;
import android.view.Surface;
import java.nio.ByteBuffer;

/** A stand-in for motu's class of this name, with the same signatures, for nativelib/c/test/ndk.sh. */
public class Ndk {
    public static byte[] assetBytes(AssetManager am, String name) { return am.files.get(name); }
    public static String[] assetFiles(AssetManager am, String dir) {
        return am.files.keySet().stream().filter(f -> f.startsWith(dir + "/")).map(f -> f.substring(dir.length() + 1)).toArray(String[]::new);
    }
    public static int[] configuration(AssetManager am) {
        int[] v = new int[25];
        for (int i = 0; i < 21; i++) v[i] = 100 + i;
        v[21] = 'f'; v[22] = 'r'; v[23] = 'C'; v[24] = 'A';
        return v;
    }
    public static int[] surfaceSize(Surface s) { return new int[] {s.width, s.height}; }
    public static boolean bitmapSwapsRB() { return true; }
    public static boolean post(Surface s, ByteBuffer b, int w, int h, int format) {
        s.last = new byte[b.remaining()];
        b.get(s.last);
        s.posts++;
        return w == s.width && h == s.height && (format == 1 || format == 4);
    }
    public static String[] sensorInfo(int type) {
        return type != 1 ? null : new String[] {"Accel", "Maker", "android.sensor.accelerometer", "0.5", "10000", "39.25", "0", "0", "0", "0"};
    }
    static class Queue { long queue; boolean closed; }
    public static Object sensorQueue(long queue) { Queue q = new Queue(); q.queue = queue; return q; }
    /** Three events, a little later, from another thread. */
    public static boolean sensorEnable(Object q, int type, int us) {
        new Thread(() -> {
            try { Thread.sleep(30); } catch (InterruptedException e) { }
            for (int i = 1; i <= 3; i++) sensorEvent(((Queue) q).queue, type, 3, 1L << 40 | i, new float[] {i, i + 0.5f, -i});
        }).start();
        return us == 200000;
    }
    public static boolean sensorDisable(Object q, int type, int unused) { return type == 1; }
    public static boolean sensorRate(Object q, int type, int us) { return us == 5000; }
    public static boolean sensorClose(Object q, int a, int b) { return ((Queue) q).closed = true; }
    public static native void sensorEvent(long queue, int type, int accuracy, long timestamp, float[] values);
}
