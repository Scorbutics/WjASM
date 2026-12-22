import java.util.ArrayList;
import java.util.List;
import java.util.function.LongUnaryOperator;

/**
 * One group of workloads, each timed cold and warm, with a checksum of what it computed: the same on every
 * JVM, or the run is wrong whatever its speed. bench/run.js runs them on HotSpot and on WjASM and compares.
 *   java Bench <ops|programs> <seconds per workload, warm> [name filter, a regex]
 * Prints, per workload: BENCH <name> <checksum> <first ms> <warm: median ns per unit> <units per round> <rounds>
 */
public class Bench {
  /** `run` does `units` units of work and answers a checksum that only depends on `units`. */
  record Work(String name, int units, LongUnaryOperator run) {}

  static final List<Work> ALL = new ArrayList<>();
  static void add(String name, int units, LongUnaryOperator run) { ALL.add(new Work(name, units, run)); }

  public static void main(String[] a) throws Throwable {
    if (a[0].equals("ops")) Ops.register(); else Programs.register();
    double seconds = Double.parseDouble(a[1]);
    String only = a.length > 2 ? a[2] : "";
    for (Work w : ALL) {
      if (!only.isEmpty() && !w.name.matches(only)) continue;
      long t = System.nanoTime(), sum = w.run.applyAsLong(w.units), first = System.nanoTime() - t;
      // Warm: time enough to be compiled (a third of the budget, uncounted), then rounds until it is spent.
      long budget = (long) (seconds * 1e9), start = System.nanoTime();
      boolean same = true;
      while (System.nanoTime() - start < budget / 3) same &= w.run.applyAsLong(w.units) == sum;
      List<Long> rounds = new ArrayList<>();
      start = System.nanoTime();
      while (rounds.size() < 3 || System.nanoTime() - start < budget * 2 / 3) {
        t = System.nanoTime();
        same &= w.run.applyAsLong(w.units) == sum;
        rounds.add(System.nanoTime() - t);
      }
      rounds.sort(null);
      System.out.printf("BENCH %s %s %.2f %.2f %d %d%n", w.name, same ? Long.toHexString(sum) : "UNSTABLE", first / 1e6,
          rounds.get(rounds.size() / 2) / (double) w.units, w.units, rounds.size());
    }
  }
}
