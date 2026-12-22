import java.lang.invoke.*;

/**
 * A method handle called on a null receiver while other threads allocate. MethodHandles' linkToVirtual (and
 * linkToInterface; cpu/zero/methodHandles_zero.cpp) popped the MemberName before it threw: a collection then found the
 * call's arguments one word off, took an int for a reference and crashed. Needs -Xmn2m, and a few seconds.
 */
public class JitProbeHandleGc {
  int x = 7; int plus(int k) { return x + k; }
  static final MethodHandle PLUS;
  static { try { PLUS = MethodHandles.lookup().findVirtual(JitProbeHandleGc.class, "plus", MethodType.methodType(int.class, int.class)); } catch (ReflectiveOperationException e) { throw new Error(e); } }
  static int call(JitProbeHandleGc a, int k) throws Throwable { return (int) PLUS.invokeExact(a, k); }
  static volatile Object sink;
  public static void main(String[] a) throws Exception {
    long end = System.currentTimeMillis() + 4000; Thread[] t = new Thread[6];
    for (int i = 0; i < 6; i++) {
      int me = i;
      (t[i] = new Thread(() -> {
        JitProbeHandleGc h = new JitProbeHandleGc();
        for (int k = 0; k % 200 != 0 || System.currentTimeMillis() < end; k++)
          if (me < 3) try { call(k % 32 == 5 ? null : h, k); } catch (NullPointerException e) {} catch (Throwable e) { throw new Error(e); }
          else sink = new long[200];
      })).start();
    }
    for (Thread x : t) x.join();
    System.out.println("end");
  }
}
