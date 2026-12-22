/**
 * Monitors held by compiled code across a snapshot (jit/test/snap.sh): main takes it inside nested and recursive
 * synchronized blocks, one thread sleeps holding a lock (twice), one waits to be notified holding another, and one is
 * blocked entering a lock main holds. After the restore each must still be held, and only by its thread.
 */
public class SnapLocks {
  static final Object MAIN = new Object(), SLEEPER = new Object(), OUTER = new Object(), WAITED = new Object();
  static volatile int stage; static boolean go; static String said = "";
  static synchronized void say(String s) { said += s + "\n"; }

  static int take(boolean snap, int depth) {
    synchronized (MAIN) {
      if (depth > 0) return 1 + take(snap, depth - 1);
      Object own = new Object();
      synchronized (own) {
        int hash = System.identityHashCode(own);
        if (snap) System.out.println("Snap.take() = " + Snap.take());
        say("main holds " + Thread.holdsLock(MAIN) + Thread.holdsLock(own) + Thread.holdsLock(SLEEPER) + (hash == System.identityHashCode(own)));
      }
      say("own released " + !Thread.holdsLock(own));
      return 1;
    }
  }
  static void sleeper() {
    synchronized (SLEEPER) { synchronized (SLEEPER) {
      stage++;
      while (!go) { try { Thread.sleep(20); } catch (InterruptedException e) { return; } synchronized (WAITED) { if (go) break; } }
      say("sleeper holds " + Thread.holdsLock(SLEEPER));
    } say("sleeper still " + Thread.holdsLock(SLEEPER)); }
    say("sleeper released " + !Thread.holdsLock(SLEEPER));
  }
  static void waiter() {
    synchronized (OUTER) { synchronized (WAITED) {
      stage++;
      while (!go) { try { WAITED.wait(); } catch (InterruptedException e) { return; } }
      say("waiter holds " + Thread.holdsLock(OUTER) + Thread.holdsLock(WAITED));
    } }
  }
  static void blocked() { stage++; synchronized (MAIN) { say("blocked entered " + Thread.holdsLock(MAIN)); } }
  static int tries(Object o) { try { o.notify(); return 1; } catch (IllegalMonitorStateException e) { return 0; } }

  public static void main(String[] args) throws Exception {
    boolean snap = args.length > 0 && args[0].equals("snap");
    if (snap) System.loadLibrary("snap");
    Thread s = new Thread(SnapLocks::sleeper), w = new Thread(SnapLocks::waiter), b = new Thread(SnapLocks::blocked);
    s.start(); w.start();
    while (stage < 2) Thread.sleep(5);
    synchronized (MAIN) {
      b.start();
      while (stage < 3 || b.getState() != Thread.State.BLOCKED) Thread.sleep(5);
      say("depth " + take(snap, 12) + " " + tries(MAIN) + tries(SLEEPER));
      say("main still " + Thread.holdsLock(MAIN));
    }
    b.join();
    synchronized (WAITED) { go = true; WAITED.notifyAll(); }
    s.join(); w.join();
    synchronized (SLEEPER) { synchronized (OUTER) { synchronized (MAIN) { say("all free " + tries(MAIN) + tries(OUTER) + tries(SLEEPER)); } } }
    // The threads that ended together, in no order.
    String[] lines = said.split("\n"); java.util.Arrays.sort(lines);
    for (String l : lines) System.out.println("lock: " + l);
  }
}
