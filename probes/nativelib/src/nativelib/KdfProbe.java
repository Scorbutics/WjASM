package nativelib;

import com.psdk.zip.EpsaKdfNative;

// PSDK's libepsakdf from Java: the C harness's kdf workload (nativelib/harness/harness.c), with the same
// input and the same checksum (FNV-1a over the 64 output bytes of the first call).
//   KdfProbe N SIZE [REPS]
public class KdfProbe {
  public static void main(String[] a) {
    long t0 = System.nanoTime();
    System.loadLibrary(System.getProperty("kdf.lib", "epsakdf"));
    System.out.printf("load ns=%d%n", System.nanoTime() - t0);
    int n = Integer.parseInt(a[0]), size = Integer.parseInt(a[1]);
    int reps = a.length > 2 ? Integer.parseInt(a[2]) : 1;
    byte[] in = new byte[size];
    for (int i = 0; i < size; i++) in[i] = (byte) (i * 31 + 7);
    byte[] bid = {1, 2, 3, 4, 5, 6, 7, 8};
    EpsaKdfNative k = new EpsaKdfNative();
    for (int r = 0; r < reps; r++) {
      long fnv = 1469598103934665603L;  // the harness's offset
      long t = System.nanoTime();
      for (int i = 0; i < n; i++) {
        byte[] out = k.deriveV4Native(in, bid, 1);
        if (i == 0)
          for (int j = 0; j < 64; j++) { fnv ^= out[j] & 0xff; fnv *= 0x100000001b3L; }
      }
      double dt = System.nanoTime() - t;
      System.out.printf("kdf calls=%d size=%d ns_per_call=%.1f MBps=%.1f fnv=%016x%n", n, size, dt / n,
          2.0 * size * n / (dt / 1e9) / 1e6, fnv);
    }
  }
}
