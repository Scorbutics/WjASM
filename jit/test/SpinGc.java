/**
 * A loop without a call, while another thread collects: it looks for a safepoint at its back-edges, interpreted too
 * (Zero's interpreter did not, and System.gc() waited for a loop that waited for it).
 */
public class SpinGc {
  static volatile boolean stop;
  public static void main(String[] a) throws Exception {
    Thread t = new Thread(() -> { while (!stop) {} });
    t.start(); Thread.sleep(50); System.gc(); stop = true; t.join();
    System.out.println("collected");
  }
}
