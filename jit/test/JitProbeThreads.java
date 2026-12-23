import java.util.concurrent.CountDownLatch;

// Threads and the JIT's modules: short threads one after another (each in a worker an earlier one ran in), and
// threads that sleep while methods are compiled and then need them all. jit/test/jvm.sh runs it too with an engine that
// refuses modules (WJASM_JIT_REFUSE) and with a limit on the code (-Djit.code): the answers stay the same.
public class JitProbeThreads {
  static int m0(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 3 + (i ^ 0); return s; }
  static int m1(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 5 + (i ^ 1); return s; }
  static int m2(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 7 + (i ^ 2); return s; }
  static int m3(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 9 + (i ^ 3); return s; }
  static int m4(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 11 + (i ^ 4); return s; }
  static int m5(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 13 + (i ^ 5); return s; }
  static int m6(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 15 + (i ^ 6); return s; }
  static int m7(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 17 + (i ^ 7); return s; }
  static int m8(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 19 + (i ^ 8); return s; }
  static int m9(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 21 + (i ^ 9); return s; }
  static int m10(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 23 + (i ^ 10); return s; }
  static int m11(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 25 + (i ^ 11); return s; }
  static int m12(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 27 + (i ^ 12); return s; }
  static int m13(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 29 + (i ^ 13); return s; }
  static int m14(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 31 + (i ^ 14); return s; }
  static int m15(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 33 + (i ^ 15); return s; }
  static int m16(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 35 + (i ^ 16); return s; }
  static int m17(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 37 + (i ^ 17); return s; }
  static int m18(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 39 + (i ^ 18); return s; }
  static int m19(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 41 + (i ^ 19); return s; }
  static int m20(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 43 + (i ^ 20); return s; }
  static int m21(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 45 + (i ^ 21); return s; }
  static int m22(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 47 + (i ^ 22); return s; }
  static int m23(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 49 + (i ^ 23); return s; }
  static int m24(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 51 + (i ^ 24); return s; }
  static int m25(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 53 + (i ^ 25); return s; }
  static int m26(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 55 + (i ^ 26); return s; }
  static int m27(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 57 + (i ^ 27); return s; }
  static int m28(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 59 + (i ^ 28); return s; }
  static int m29(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 61 + (i ^ 29); return s; }
  static int m30(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 63 + (i ^ 30); return s; }
  static int m31(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 65 + (i ^ 31); return s; }
  static int m32(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 67 + (i ^ 32); return s; }
  static int m33(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 69 + (i ^ 33); return s; }
  static int m34(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 71 + (i ^ 34); return s; }
  static int m35(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 73 + (i ^ 35); return s; }
  static int m36(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 75 + (i ^ 36); return s; }
  static int m37(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 77 + (i ^ 37); return s; }
  static int m38(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 79 + (i ^ 38); return s; }
  static int m39(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 81 + (i ^ 39); return s; }
  static int m40(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 83 + (i ^ 40); return s; }
  static int m41(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 85 + (i ^ 41); return s; }
  static int m42(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 87 + (i ^ 42); return s; }
  static int m43(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 89 + (i ^ 43); return s; }
  static int m44(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 91 + (i ^ 44); return s; }
  static int m45(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 93 + (i ^ 45); return s; }
  static int m46(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 95 + (i ^ 46); return s; }
  static int m47(int x) { int s = x; for (int i = 0; i < 5; i++) s = s * 97 + (i ^ 47); return s; }
  static int call(int which, int x) {
    switch (which) {
      case 0: return m0(x);
      case 1: return m1(x);
      case 2: return m2(x);
      case 3: return m3(x);
      case 4: return m4(x);
      case 5: return m5(x);
      case 6: return m6(x);
      case 7: return m7(x);
      case 8: return m8(x);
      case 9: return m9(x);
      case 10: return m10(x);
      case 11: return m11(x);
      case 12: return m12(x);
      case 13: return m13(x);
      case 14: return m14(x);
      case 15: return m15(x);
      case 16: return m16(x);
      case 17: return m17(x);
      case 18: return m18(x);
      case 19: return m19(x);
      case 20: return m20(x);
      case 21: return m21(x);
      case 22: return m22(x);
      case 23: return m23(x);
      case 24: return m24(x);
      case 25: return m25(x);
      case 26: return m26(x);
      case 27: return m27(x);
      case 28: return m28(x);
      case 29: return m29(x);
      case 30: return m30(x);
      case 31: return m31(x);
      case 32: return m32(x);
      case 33: return m33(x);
      case 34: return m34(x);
      case 35: return m35(x);
      case 36: return m36(x);
      case 37: return m37(x);
      case 38: return m38(x);
      case 39: return m39(x);
      case 40: return m40(x);
      case 41: return m41(x);
      case 42: return m42(x);
      case 43: return m43(x);
      case 44: return m44(x);
      case 45: return m45(x);
      case 46: return m46(x);
      case 47: return m47(x);
      default: return x;
    }
  }
  // Every method up to `count`, often enough to be compiled (-Djit.threshold=20), loops and a throw among them.
  static long run(int from, int count, int rounds) {
    long sum = 0;
    for (int r = 0; r < rounds; r++) for (int i = from; i < count; i++) sum = sum * 31 + call(i, r + i);
    try { sum += fail((int) sum); } catch (IllegalStateException e) { sum += e.getMessage().length(); }
    return sum;
  }
  static int fail(int x) { if (x != 0) throw new IllegalStateException("x" + (x & 1)); return x; }

  static long[] answers = new long[64];
  static Thread start(int slot, int from, int count, int rounds, CountDownLatch go) {
    Thread t = new Thread(() -> {
      long before = run(0, 4, 40);
      try { if (go != null) go.await(); } catch (InterruptedException e) { throw new RuntimeException(e); }
      answers[slot] = before * 7 + run(from, count, rounds);
    });
    t.start();
    return t;
  }

  public static void main(String[] args) throws Exception {
    System.out.println("main " + run(0, 8, 100));
    for (int i = 0; i < 24; i++) { start(i, 0, 8 + i, 60, null).join(); System.out.println("short " + i + " " + answers[i]); }
    CountDownLatch go = new CountDownLatch(1);
    Thread[] asleep = new Thread[6];
    for (int i = 0; i < asleep.length; i++) asleep[i] = start(30 + i, 0, 48, 50 + i, go);
    Thread.sleep(300);
    System.out.println("main " + run(8, 48, 200));
    go.countDown();
    for (int i = 0; i < asleep.length; i++) { asleep[i].join(); System.out.println("asleep " + i + " " + answers[30 + i]); }
  }
}
