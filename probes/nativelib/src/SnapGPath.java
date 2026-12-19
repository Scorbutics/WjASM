// Path A across a snapshot: load graphics-path ("gpath"), build an iterator's path in native memory, take a
// snapshot (Snap.take(), snap/jvm-node.js snapshot), then use both. Run once to take it, once restored.
public class SnapGPath {
  public static void main(String[] a) {
    System.loadLibrary("gpath");
    long t0 = System.nanoTime();
    nativelib.GPathProbe.conic(1000);
    nativelib.GPathProbe.iter(10);
    System.out.printf("before snapshot (%d ms)%n", (System.nanoTime() - t0) / 1000000);
    int r = Snap.take();
    System.out.printf("after take: %d, generation %d%n", r, Snap.generation());
    nativelib.GPathProbe.conic(1000);
    nativelib.GPathProbe.iter(10);
  }
}
