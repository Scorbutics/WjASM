package org.robolectric.internal.bytecode;

import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.LongAdder;

/**
 * motu spike-B probe, off unless -Dmotu.countNatives=true: counts every call into
 * org.robolectric.nativeruntime.*Natives (the JNI surface of Robolectric's native graphics), so a
 * browser port knows which natives a real frame needs and how often it crosses into them.
 * MOTU_NATIVES_RESET / dump() bracket a window; dump prints "count owner.name" lines.
 */
public final class MotuNativeCount {
  public static final boolean ON = Boolean.getBoolean("motu.countNatives");
  private static final Map<String, LongAdder> HITS = new ConcurrentHashMap<>();

  /** Called by MotuClassFix for each class it instruments (kept as a hook; it records nothing). */
  static void rewrote(String owner) {}

  public static void hit(String id) {
    HITS.computeIfAbsent(id, k -> new LongAdder()).increment();
  }

  public static void reset() {
    HITS.clear();
  }

  public static String dump(String label) {
    StringBuilder b = new StringBuilder("MOTU_NATIVES " + label + " distinct=" + HITS.size());
    long total = 0;
    for (LongAdder a : HITS.values()) total += a.sum();
    b.append(" total=").append(total).append('\n');
    HITS.entrySet().stream()
        .sorted((x, y) -> Long.compare(y.getValue().sum(), x.getValue().sum()))
        .forEach(e -> b.append(e.getValue().sum()).append(' ').append(e.getKey()).append('\n'));
    return b.toString();
  }

  private MotuNativeCount() {}
}
