package org.robolectric.internal.bytecode;

import java.io.File;
import java.lang.management.ManagementFactory;
import java.lang.management.MemoryPoolMXBean;
import java.lang.management.MemoryUsage;

/**
 * Spike only (spikes/wasm-jvm, -Dmotu.snapgc=true). A snapshot stores every non-zero 64 KB page of
 * linear memory, and dead objects keep their bytes until something overwrites them: a full young
 * generation is ~160 MB of a 430 MB snapshot. Asked by snap/jvm-node.js before it parks the threads
 * (the file /tmp/motu-snapgc, the JVM's own /tmp), this thread collects, then zeroes the free heap the
 * only way Java can, by allocating arrays over it (an allocation is zero-filled) and dropping them, and
 * collects again so the heap is empty, and zero, where those arrays were. It answers with
 * /tmp/motu-snapgc.done (a line of numbers) and ends, so the snapshot has no extra thread.
 */
public final class MotuSnapGc {
  private static final File ASK = new File("/tmp/motu-snapgc");
  private static final File DONE = new File("/tmp/motu-snapgc.done");
  private static final long MARGIN = 4L << 20;

  static void start() {
    if (!"true".equals(System.getProperty("motu.snapgc"))) return;
    Thread t = new Thread(MotuSnapGc::run, "motu-snapgc");
    t.setDaemon(true);
    t.start();
  }

  private static void run() {
    try {
      while (!ASK.exists()) Thread.sleep(20);
      long t0 = System.nanoTime();
      System.gc();
      long zeroed = 0;
      // The old generation first: an array too large for the young one is allocated there directly.
      for (MemoryPoolMXBean p : ManagementFactory.getMemoryPoolMXBeans()) {
        if (!p.getName().contains("Tenured") && !p.getName().contains("Old")) continue;
        zeroed += fill(p);
      }
      System.gc();
      for (MemoryPoolMXBean p : ManagementFactory.getMemoryPoolMXBeans()) {
        if (!p.getName().contains("Eden")) continue;
        zeroed += fill(p);
      }
      System.gc();
      StringBuilder pools = new StringBuilder();
      for (MemoryPoolMXBean p : ManagementFactory.getMemoryPoolMXBeans()) {
        MemoryUsage u = p.getUsage();
        pools.append(String.format(" %s=%d/%dMB", p.getName().replace(' ', '_'), u.getUsed() >> 20, u.getCommitted() >> 20));
      }
      String line = zeroed + " " + (System.nanoTime() - t0) / 1_000_000 + pools + "\n";
      java.nio.file.Files.writeString(DONE.toPath(), line);
    } catch (Throwable e) {
      try { java.nio.file.Files.writeString(DONE.toPath(), "error " + e + "\n"); } catch (Throwable ignored) { }
    }
  }

  // One array over the pool's free committed space (less a margin), dropped at once.
  private static long fill(MemoryPoolMXBean p) {
    MemoryUsage u = p.getUsage();
    long free = u.getCommitted() - u.getUsed() - MARGIN;
    if (free < (1 << 20)) return 0;
    long n = Math.min(free, Integer.MAX_VALUE - 16);
    try {
      byte[] a = new byte[(int) n];
      return a.length;
    } catch (OutOfMemoryError e) {
      return 0;
    }
  }
}
