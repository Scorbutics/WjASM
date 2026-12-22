import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

/**
 * Known: a deep recursion that is still interpreted can end the process ("RangeError: Maximum call stack size
 * exceeded"), with -Djit=false too: the interpreter's limits do not see the wasm engine's own stack (docs/jit.md, "Known
 * not to work"). HotSpot prints "overflowed 12". Compiled code is checked by JitProbeOverflow.
 *   javac -d <dir> ColdOverflow.java && node snap/jvm-node.js run <site> <dir> -Djit=false -cp /work/host ColdOverflow
 */
public class ColdOverflow {
  static MethodHandle self;
  static int handle(int n) throws Throwable { return (int) self.invokeExact(n + 1) + 1; }
  public static void main(String[] args) throws Throwable {
    self = MethodHandles.lookup().findStatic(ColdOverflow.class, "handle", MethodType.methodType(int.class, int.class));
    int n = 0;
    for (int i = 0; i < 12; i++) try { handle(0); } catch (StackOverflowError e) { n++; }
    System.out.println("overflowed " + n);
  }
}
