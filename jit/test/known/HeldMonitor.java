import java.lang.classfile.ClassFile;
import java.lang.constant.*;
import java.lang.invoke.*;

/**
 * Known: a method that returns, or throws, with a monitor still held (javac never writes one). HotSpot and
 * Zero's interpreter unlock the object and throw IllegalMonitorStateException; compiled by the JIT it returns
 * 1 and the object stays locked: jit_run (jit_frame.inline.hpp) leaves the frame without a look at its monitor
 * slots, which the interpreter's return path does (bytecodeInterpreter.cpp, handle_return).
 *   ... run <site> <dir> -Djit=true -Djit.threshold=20 -cp /work/host HeldMonitor
 * HotSpot: 100 rounds of "IllegalMonitorStateException held false". The JIT, from round 20: "returned 1 held true".
 */
public class HeldMonitor {
  public static void main(String[] a) throws Throwable {
    MethodTypeDesc t = MethodTypeDesc.of(ConstantDescs.CD_int, ConstantDescs.CD_Object);
    byte[] b = ClassFile.of().build(ClassDesc.of("Held"), c -> c.withMethodBody("enter", t, ClassFile.ACC_STATIC | ClassFile.ACC_PUBLIC, x -> x.aload(0).monitorenter().iconst_1().ireturn()));
    MethodHandles.Lookup l = MethodHandles.lookup().defineHiddenClass(b, true);
    MethodHandle enter = l.findStatic(l.lookupClass(), "enter", MethodType.methodType(int.class, Object.class));
    String last = "";
    for (int i = 0; i < 100; i++) {
      Object o = new Object(); String s;
      try { s = "returned " + (int) enter.invokeExact(o); } catch (IllegalMonitorStateException e) { s = "IllegalMonitorStateException"; }
      s += " held " + Thread.holdsLock(o);
      if (!s.equals(last)) System.out.println("from round " + i + ": " + s);
      last = s;
    }
  }
}
