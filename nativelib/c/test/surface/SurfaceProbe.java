package nativelib;

import android.view.Surface;

/** surface.c's functions. */
public class SurfaceProbe {
    static { System.loadLibrary("surface_probe"); }
    public static native void start(Surface surface, boolean gl, int frameMs);
    public static native void stop();
    public static native String state();
}
