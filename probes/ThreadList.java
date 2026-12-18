// Phase 0 probe: which threads does a trivial program see, and what is
// each one doing? Run with -Xlog:os+thread to also see the VM's internal
// threads (VM Thread, GC, watcher...), which Java cannot enumerate.
import java.util.Map;

public class ThreadList {
  public static void main(String[] args) throws Exception {
    long t0 = System.nanoTime();
    // A little work so lazily started threads (Common-Cleaner...) appear.
    StringBuilder sb = new StringBuilder();
    for (int i = 0; i < 1000; i++) sb.append(i);
    System.gc();
    Thread.sleep(50);
    Map<Thread, StackTraceElement[]> all = Thread.getAllStackTraces();
    System.out.println("java threads: " + all.size());
    for (Map.Entry<Thread, StackTraceElement[]> e : all.entrySet()) {
      Thread t = e.getKey();
      StackTraceElement[] st = e.getValue();
      System.out.printf("  %-24s daemon=%-5s state=%-13s depth=%d top=%s%n",
          t.getName(), t.isDaemon(), t.getState(), st.length,
          st.length > 0 ? st[0] : "-");
    }
    System.out.printf("main took %.1f ms%n", (System.nanoTime() - t0) / 1e6);
  }
}
