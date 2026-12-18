// Phase 1 bisection: the snapshot is taken by a thread other than main.
public class Taker {
  public static void main(String[] args) throws Exception {
    System.loadLibrary("snap");
    int[] r = new int[1];
    Thread t = new Thread(() -> { r[0] = Snap.take(); System.out.println("taker: restored=" + r[0]); }, "taker");
    t.start();
    t.join();
    System.out.println("main: joined, restored=" + r[0] + ", generation " + Snap.generation());
  }
}
