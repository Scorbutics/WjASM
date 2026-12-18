// Phase 1 probe: a JVM with state, snapshotted while its threads wait, and
// continued in a fresh instance.
//   java SnapProbe          run straight through (Snap is never called)
//   java SnapProbe snap     take a snapshot once the state is built
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;

public class SnapProbe {
  static final Map<String, Long> STATE = new HashMap<>();
  static final Object LOCK = new Object();
  static boolean go;
  static long waiterSaw;

  static final class Loaded {  // initialised before the snapshot
    static final long STAMP;
    static { long s = 17; for (int i = 0; i < 1000; i++) s = s * 31 + i; STAMP = s; }
  }

  static long fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

  public static void main(String[] args) throws Exception {
    boolean snap = args.length > 0 && args[0].equals("snap");
    for (int i = 0; i < 2000; i++) STATE.put("k" + i, (long) i * i);
    long stamp = Loaded.STAMP;

    // A Java thread waiting on a monitor, deep in a call chain.
    Thread waiter = new Thread(() -> deepWait(40), "probe-waiter");
    waiter.start();
    // A pool thread parked in LockSupport (j.u.c.).
    ExecutorService pool = Executors.newSingleThreadExecutor();
    Future<Long> warm = pool.submit(() -> fib(18));
    long warmed = warm.get();
    Thread.sleep(100);  // let the waiter reach wait()

    if (snap) {
      System.loadLibrary("snap");
      long t = System.nanoTime();
      int restored = Snap.take();
      System.out.println("Snap.take() = " + restored + ", generation " + Snap.generation()
          + ", nanoTime moved " + ((System.nanoTime() - t) >= 0 ? "forward" : "BACKWARDS"));
    }

    synchronized (LOCK) { go = true; LOCK.notifyAll(); }
    waiter.join();
    long fromPool = pool.submit(() -> fib(20)).get();
    pool.shutdown();
    System.gc();
    // Allocate after the GC: the heap keeps working.
    long sum = 0;
    for (int i = 0; i < 2000; i++) sum += STATE.get("k" + i);
    StringBuilder sb = new StringBuilder();
    for (int i = 0; i < 20000; i++) sb.append((char) ('a' + i % 26));
    System.out.println("state sum " + sum + " (expect " + expectedSum() + ")");
    System.out.println("class stamp " + stamp + " = " + Loaded.STAMP);
    System.out.println("waiter saw " + waiterSaw + ", pool warmed " + warmed + " then " + fromPool);
    System.out.println("string hash " + sb.toString().hashCode());
    System.out.println("threads now " + Thread.getAllStackTraces().size());
  }

  static long expectedSum() { long s = 0; for (long i = 0; i < 2000; i++) s += i * i; return s; }

  static void deepWait(int depth) {
    if (depth > 0) { deepWait(depth - 1); return; }
    synchronized (LOCK) {
      while (!go) { try { LOCK.wait(); } catch (InterruptedException e) { return; } }
      waiterSaw = STATE.size();
    }
  }
}
