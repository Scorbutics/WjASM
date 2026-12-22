/**
 * Known: hangs with the interpreter (-Djit=false, or the JIT, as a running loop stays interpreted); ends with
 * -Djit=true -Djit.eager=true, whose code polls. Zero's back-edges never look for a safepoint
 * (DO_BACKEDGE_CHECKS, bytecodeInterpreter.cpp; only returns do), so System.gc() waits for a loop without a
 * call, which here waits for System.gc(). HotSpot prints "collected".
 *   javac -d <dir> SpinGc.java && node snap/jvm-node.js run <site> <dir> -Djit=true -cp /work/host SpinGc
 */
public class SpinGc {
  static volatile boolean stop;
  public static void main(String[] a) throws Exception {
    Thread t = new Thread(() -> { while (!stop) {} });
    t.start(); Thread.sleep(50); System.gc(); stop = true; t.join();
    System.out.println("collected");
  }
}
