import java.lang.invoke.*;

/**
 * Known: the VM crashes in a collection, JIT or not ("null function", DefNewGeneration::copy_to_survivor_space
 * under frame::oops_do_internal), when one thread calls a method handle on a null receiver while others allocate.
 * MethodHandles::method_handle_entry_linkToVirtual (and linkToInterface; cpu/zero/methodHandles_zero.cpp) pops the
 * MemberName off the caller's stack, and only then finds the null and throws: the collection that may come with
 * the exception finds the call's arguments from the top of the stack (ArgumentOopFinder, frame.cpp), one word off,
 * and takes an int for a reference. Branch jit/handle-null puts the MemberName back before throw_NPE.
 *   ... run <site> <dir> -XX:+UseSerialGC -Xmn2m -cp /work/host HandleGc      HotSpot, and a fixed engine: "end"
 */
public class HandleGc {
  int x = 7; int plus(int k) { return x + k; }
  static final MethodHandle PLUS;
  static { try { PLUS = MethodHandles.lookup().findVirtual(HandleGc.class, "plus", MethodType.methodType(int.class, int.class)); } catch (ReflectiveOperationException e) { throw new Error(e); } }
  static int call(HandleGc a, int k) throws Throwable { return (int) PLUS.invokeExact(a, k); }
  static volatile Object sink;
  public static void main(String[] a) throws Exception {
    long end = System.currentTimeMillis() + 4000; Thread[] t = new Thread[6];
    for (int i = 0; i < 6; i++) {
      int me = i;
      (t[i] = new Thread(() -> {
        HandleGc h = new HandleGc();
        for (int k = 0; System.currentTimeMillis() < end; k++)
          if (me < 3) try { call(k % 32 == 5 ? null : h, k); } catch (NullPointerException e) {} catch (Throwable e) { throw new Error(e); }
          else sink = new long[200];
      })).start();
    }
    for (Thread x : t) x.join();
    System.out.println("end");
  }
}
