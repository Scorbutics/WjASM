package org.robolectric.internal.bytecode;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * motu browser patch: the boot class archive. A browser JVM pays about a millisecond and a half per class
 * to find it among the jars, read and inflate it, and run MotuClassFix over it; a boot defines thousands.
 * Staging (tools/MotuBootArchive) packs, once, the bytes SandboxClassLoader WOULD have defined for
 * every class a recorded boot loaded without instrumenting — found where the loader finds it, already
 * fixed — into one file (-Dmotu.bootClasses), read here in one go.
 *
 * <p>A cache, not a second source: the loader still asks Robolectric whether each class must be
 * instrumented and takes its normal path if so, and a class the archive lacks (the list is from an
 * earlier boot) takes the normal path too. The bytes are rebuilt from the jars at every stage.
 *
 * <p>-Dmotu.recordBoot=true: print every class defined without instrumenting (MOTU_BOOTCLASSES lines),
 * for record-boot.mjs to turn into the list.
 *
 * <p>Format: "MBC1", int count, then per class: u2 name length, UTF-8 name, int length, bytes.
 */
final class MotuBootClasses {
  static final boolean RECORD = Boolean.getBoolean("motu.recordBoot");

  private static byte[] data;
  private static Map<String, Long> index;
  public static volatile int used;
  public static volatile long usedNs;

  private MotuBootClasses() {}

  /** The archived bytes of [className], or null. */
  static synchronized byte[] get(String className) {
    if (index == null) load();
    Long at = index.get(className);
    if (at == null) return null;
    int off = (int) (at >>> 32), len = (int) (long) at;
    byte[] out = new byte[len];
    System.arraycopy(data, off, out, 0, len);
    return out;
  }

  private static void load() {
    index = new HashMap<>();
    String path = System.getProperty("motu.bootClasses", "");
    if (path.isEmpty() || RECORD) return;
    long t = System.nanoTime();
    try {
      // In the page's memory (/str/): the page fetches it from the start, compressed, and adds it when it
      // has arrived — wait for that here, at the first class looked up, not before the JVM starts.
      if (path.startsWith("/str/")) motuAwait(path);
      long waited = System.nanoTime() - t;
      if (waited > 50_000_000L) System.out.println("MOTU_BOOT_ARCHIVE waited " + waited / 1_000_000 + " ms for the page");
      t = System.nanoTime();
      data = Files.readAllBytes(Paths.get(path));
      int p = 0;
      if (data.length < 8 || data[0] != 'M' || data[1] != 'B' || data[2] != 'C' || data[3] != '1') {
        throw new IllegalStateException("not a boot class archive");
      }
      p = 4;
      int count = readInt(data, p);
      p += 4;
      for (int i = 0; i < count; i++) {
        int nameLen = ((data[p] & 0xff) << 8) | (data[p + 1] & 0xff);
        p += 2;
        String name = new String(data, p, nameLen, StandardCharsets.UTF_8);
        p += nameLen;
        int len = readInt(data, p);
        p += 4;
        index.put(name, ((long) p << 32) | (len & 0xffffffffL));
        p += len;
      }
      System.out.println("MOTU_BOOT_ARCHIVE " + count + " classes, " + data.length / 1024 + " KB, read in "
          + (System.nanoTime() - t) / 1_000_000 + " ms");
    } catch (Exception | UnsatisfiedLinkError e) {
      // No archive is only slower: every class takes the normal path.
      System.out.println("MOTU_BOOT_ARCHIVE not used (" + path + "): " + e);
      index.clear();
      data = null;
    }
  }

  /** Implemented by the page (index.html): returns once the archive is in /str/, or will never be. */
  private static native void motuAwait(String path);

  private static int readInt(byte[] b, int p) {
    return ((b[p] & 0xff) << 24) | ((b[p + 1] & 0xff) << 16) | ((b[p + 2] & 0xff) << 8) | (b[p + 3] & 0xff);
  }

  private static final List<String> recorded = new ArrayList<>();
  private static Thread printer;

  /** With -Dmotu.recordBoot: note a class defined without instrumenting. */
  static void record(String className) {
    if (!RECORD) return;
    synchronized (recorded) {
      recorded.add(className);
      if (printer == null) {
        printer = new Thread(MotuBootClasses::printLoop, "motu-record-boot");
        printer.setDaemon(true);
        printer.start();
      }
    }
  }

  private static void printLoop() {
    int printed = 0;
    while (true) {
      try {
        Thread.sleep(1000);
      } catch (InterruptedException e) {
        return;
      }
      List<String> batch;
      synchronized (recorded) {
        batch = new ArrayList<>(recorded.subList(printed, recorded.size()));
      }
      for (int i = 0; i < batch.size(); i += 200) {
        System.out.println("MOTU_BOOTCLASSES " + String.join(" ", batch.subList(i, Math.min(batch.size(), i + 200))));
      }
      printed += batch.size();
    }
  }
}
