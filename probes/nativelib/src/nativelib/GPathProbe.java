package nativelib;

import android.graphics.Path;
import androidx.graphics.path.ConicConverter;
import androidx.graphics.path.PathIteratorPreApi34Impl;

/**
 * graphics-path's natives called from Java, the same workloads as nativelib/harness/harness.c:
 *   conic N: internalConicToQuadratics over 64 fixed conics, N calls;
 *   iter N:  the iterator over a synthetic 256-verb path, N/100 passes;
 *   peek N:  internalPathIteratorPeek, a (J)I native doing almost nothing: the cost of a JNI call;
 *   conic6 N: conic, but each call gets its own 6-float array (Get/ReleaseFloatArrayElements copy less).
 * Output lines match the harness's (ns per call, float sum, FNV-1a over the float bits).
 *   java -cp ... nativelib.GPathProbe all N [repeats]
 */
public final class GPathProbe {
  public static native long makePath();

  static int lcg;
  static float rnd(float lo, float hi) {
    lcg = lcg * 1664525 + 1013904223;
    return lo + (hi - lo) * ((lcg >>> 8) / 16777216.0f);
  }

  static double sum;
  static long fnv;
  static void reset() { sum = 0; fnv = 0xcbf29ce484222325L; }
  static void mix(float[] p, int n) {
    for (int i = 0; i < n; i++) {
      int b = Float.floatToRawIntBits(p[i]);
      sum += p[i];
      for (int k = 0; k < 4; k++) { fnv ^= (b >>> (8 * k)) & 0xff; fnv *= 1099511628211L; }
    }
  }

  public static void conic(long n) {
    float[] pts = new float[64 * 6], w = new float[64], quad = new float[130];
    lcg = 12345;
    for (int i = 0; i < pts.length; i++) pts[i] = rnd(-500, 500);
    for (int i = 0; i < 64; i++) w[i] = rnd(0.2f, 3.0f);
    ConicConverter c = new ConicConverter();
    reset();
    long quads = 0;
    long t0 = System.nanoTime();
    for (long i = 0; i < n; i++) {
      int k = (int) (i % 64);
      int q = c.internalConicToQuadratics(pts, k * 6, quad, w[k], 0.25f);
      quads += q;
      if (i < 64) mix(quad, 2 + 4 * q);
    }
    double t = System.nanoTime() - t0;
    System.out.printf("conic calls=%d ns_per_call=%.1f quads=%d sum=%.6f fnv=%016x%n", n, t / n, quads, sum, fnv);
  }

  static void conic6(long n) {
    float[][] pts = new float[64][6];
    float[] w = new float[64], quad = new float[130];
    lcg = 12345;
    for (int i = 0; i < 64 * 6; i++) pts[i / 6][i % 6] = rnd(-500, 500);
    for (int i = 0; i < 64; i++) w[i] = rnd(0.2f, 3.0f);
    ConicConverter c = new ConicConverter();
    reset();
    long quads = 0;
    long t0 = System.nanoTime();
    for (long i = 0; i < n; i++) {
      int k = (int) (i % 64);
      int q = c.internalConicToQuadratics(pts[k], 0, quad, w[k], 0.25f);
      quads += q;
      if (i < 64) mix(quad, 2 + 4 * q);
    }
    double t = System.nanoTime() - t0;
    System.out.printf("conic6 calls=%d ns_per_call=%.1f quads=%d sum=%.6f fnv=%016x%n", n, t / n, quads, sum, fnv);
  }

  static void peek(long n) {
    Path path = new Path();
    path.mNativePath = makePath();
    PathIteratorPreApi34Impl p = new PathIteratorPreApi34Impl();
    long it = p.createInternalPathIterator(path, 1, 0.25f);
    long acc = 0;
    long t0 = System.nanoTime();
    for (long i = 0; i < n; i++) acc += p.internalPathIteratorPeek(it);
    double t = System.nanoTime() - t0;
    p.destroyInternalPathIterator(it);
    System.out.printf("peek calls=%d ns_per_call=%.1f acc=%d%n", n, t / n, acc);
  }

  public static void iter(long n) {
    Path path = new Path();
    path.mNativePath = makePath();
    PathIteratorPreApi34Impl p = new PathIteratorPreApi34Impl();
    float[] out = new float[8], vf = new float[1];
    int[] used = {2, 4, 6, 6, 8, 0, 0};
    reset();
    long segs = 0, calls = 0;
    long t0 = System.nanoTime();
    for (long i = 0; i < n; i++) {
      long it = p.createInternalPathIterator(path, 1, 0.25f);
      calls++;
      while (p.internalPathIteratorHasNext(it)) {
        int v = p.internalPathIteratorNext(it, out, 0);
        calls += 2;
        segs++;
        if (i == 0) { vf[0] = v; mix(vf, 1); mix(out, v >= 0 && v < 7 ? used[v] : 0); }
      }
      calls++;
      p.destroyInternalPathIterator(it);
      calls++;
    }
    double t = System.nanoTime() - t0;
    System.out.printf("iter passes=%d calls=%d ns_per_call=%.1f ns_per_pass=%.0f segs_per_pass=%d sum=%.6f fnv=%016x%n",
        n, calls, t / calls, t / n, segs / n, sum, fnv);
  }

  public static void main(String[] a) {
    long t0 = System.nanoTime();
    System.loadLibrary(System.getProperty("gpath.lib", "gpath"));  // a translated APK: androidx.graphics.path
    System.out.printf("load ns=%d%n", System.nanoTime() - t0);
    long n = Long.parseLong(a[1]);
    int reps = a.length > 2 ? Integer.parseInt(a[2]) : 1;
    for (int r = 0; r < reps; r++) {
      if (a[0].equals("conic") || a[0].equals("all")) conic(n);
      if (a[0].equals("iter") || a[0].equals("all")) iter(Math.max(1, n / 100));
      if (a[0].equals("conic6") || a[0].equals("all")) conic6(n);
      if (a[0].equals("peek") || a[0].equals("all")) peek(n);
    }
  }
}
