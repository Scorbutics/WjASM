package org.robolectric.internal.bytecode;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/**
 * Browser only: decides, once per instrumented method, whether its delegator may call a body directly
 * instead of going through invokedynamic (the delegator prologue is written by MotuClassFix).
 *
 * <p>Under Robolectric every android.* method is entered through an invokedynamic whose target is a
 * chain of MethodHandles. On CheerpJ a MethodHandle call costs ~1.4 µs and the chain ~28 µs, which made
 * every framework call 4,000× slower than on a device. Robolectric's own lookup
 * (findShadowMethodHandle) says what the chain would end in; three answers become direct calls:
 *
 * <ul>
 *   <li>1: no shadow — the original body;
 *   <li>2: a native called by default — its $$nativeBinding;
 *   <li>4: a static shadow method with the delegator's exact signature, for a static method — through
 *       two generated stubs: one with the fixed name the delegator already calls
 *       ({@code Owner$$motu$directN}), which calls one in the shadow's package (shadow methods are
 *       usually protected), which calls the shadow method. The sandbox loader asks
 *       {@link #stubBytes} for them on first use; CheerpJ resolves the reference only when the branch
 *       first runs, which is after this decision.
 * </ul>
 *
 * <p>Anything else (a static shadow standing in for an instance method; a @Filter; a decorated handle) keeps
 * the invokedynamic. What is given up in the direct cases: the per-class SwitchPoint (Robolectric
 * invalidates it when the shadow map changes, between test classes — the renderer is one test) and
 * cleanStackTraces (cosmetic). Decisions are only made once {@link #ready} is set, from inside the
 * running test, so the shadow map they read is the final one; before that every call takes the
 * invokedynamic, as before.
 *
 * <p>Lives in org.robolectric.internal, which the sandbox class loader never acquires: instrumented
 * classes and the renderer see this one class.
 */
public final class MotuDirect {
  /** Set from inside the test (the shadow map is configured); -Dmotu.direct=false keeps it off. */
  public static volatile boolean ready;

  public static final boolean ENABLED = !"false".equals(System.getProperty("motu.direct"));

  /** Delegators given the prologue (MotuClassFix), whether or not they were called since. */
  public static volatile long rewrittenMethods;

  public static volatile int original;
  public static volatile int nativeBinding;
  public static volatile int staticShadow;
  public static volatile int instanceShadow;
  public static volatile int indy;
  public static volatile int failed;
  public static volatile String firstFailure;
  private static final StringBuilder indyNames = new StringBuilder();

  /** A stub to generate on request: binary name -> what its one method calls. */
  private static final class Plan {
    final String calleeOwner; // internal name
    final String calleeName;
    final String desc; // the stub's own descriptor
    final boolean viaShadow; // arg 0 is the instance: call calleeName on its shadow

    Plan(String calleeOwner, String calleeName, String desc, boolean viaShadow) {
      this.calleeOwner = calleeOwner;
      this.calleeName = calleeName;
      this.desc = desc;
      this.viaShadow = viaShadow;
    }
  }

  private static final Map<String, Plan> plans = new ConcurrentHashMap<>();
  private static final AtomicInteger stubs = new AtomicInteger();

  /**
   * 0 = not decided yet (ask again next call), 1 = original body, 2 = native binding, 3 =
   * invokedynamic, 4 = shadow method through [stub].
   */
  public static byte decide(
      Class<?> c, String name, String desc, boolean isStatic, boolean isNative, String stub) {
    if (!ready || !ENABLED) return 0;
    try {
      MethodType type = MethodType.fromMethodDescriptorString(desc, c.getClassLoader());
      if (!isStatic) type = type.insertParameterTypes(0, c);
      MethodHandle mh = (MethodHandle) finder(c.getClassLoader()).invoke(null, c, name, type, isStatic, isNative);
      if (mh == null) {
        original++;
        return 1;
      }
      Method target = reveal(mh);
      if (isNative && target != null && target.getDeclaringClass() == c
          && target.getName().equals(ShadowConstants.ROBO_PREFIX + name + "$nativeBinding")) {
        nativeBinding++;
        return 2;
      }
      if (isStatic && target != null && target.getDeclaringClass() != c
          && Modifier.isStatic(target.getModifiers())
          && !Modifier.isPrivate(target.getModifiers())
          && Type.getMethodDescriptor(target).equals(desc)) {
        // Stub 2 lives in the shadow's package, where a protected static method is accessible.
        String shadow = Type.getInternalName(target.getDeclaringClass());
        String second = shadow + "$$motu$" + target.getName() + "$" + stubs.incrementAndGet();
        plans.put(second.replace('/', '.'), new Plan(shadow, target.getName(), desc, false));
        plans.put(stub, new Plan(second, "call", desc, false));
        staticShadow++;
        return 4;
      }
      if (!isStatic && target != null && target.getDeclaringClass() != c
          && !Modifier.isStatic(target.getModifiers())
          && !Modifier.isPrivate(target.getModifiers())
          && Type.getMethodDescriptor(target).equals(desc)) {
        // What InvokeDynamicSupport.bindCallSite puts in front of an instance shadow method (its
        // GET_SHADOW filter): the object's $$robo$getData(), cast to the shadow class, then a virtual
        // call — so a subclass's shadow still wins, as with the handle.
        String shadow = Type.getInternalName(target.getDeclaringClass());
        String second = shadow + "$$motu$" + target.getName() + "$" + stubs.incrementAndGet();
        String stubDesc = "(" + Type.getDescriptor(c) + desc.substring(1);
        plans.put(second.replace('/', '.'), new Plan(shadow, target.getName(), stubDesc, true));
        plans.put(stub, new Plan(second, "call", stubDesc, false));
        instanceShadow++;
        return 4;
      }
      indy++;
      if (indyNames.length() < 2000) {
        indyNames.append(indyNames.length() == 0 ? "" : ", ").append(c.getSimpleName()).append('.').append(name)
            .append(target == null ? " (adapted)" : " -> " + target.getDeclaringClass().getSimpleName()
                + (Modifier.isStatic(target.getModifiers()) ? " static" : ""));
      }
      return 3;
    } catch (Throwable t) {
      if (failed++ == 0) firstFailure = c.getName() + "." + name + desc + ": " + t;
      return 3;
    }
  }

  /** The method a direct handle calls, or null (a decorated or adapted handle). */
  private static Method reveal(MethodHandle mh) {
    try {
      return MethodHandles.reflectAs(Method.class, mh);
    } catch (Throwable t) {
      return null;
    }
  }

  /**
   * The bytes of a stub decide() planned, or null for any other class: a public class with one
   * {@code public static call(desc)} that passes its arguments to the planned callee.
   */
  public static byte[] stubBytes(String binaryName) {
    if (!binaryName.contains("$$motu$")) return null;
    Plan plan = plans.get(binaryName);
    if (plan == null) return null;
    String internal = binaryName.replace('.', '/');
    ClassWriter w = new ClassWriter(ClassWriter.COMPUTE_MAXS);
    w.visit(Opcodes.V11, Opcodes.ACC_PUBLIC | Opcodes.ACC_FINAL | Opcodes.ACC_SYNTHETIC, internal, null,
        "java/lang/Object", null);
    MethodVisitor m = w.visitMethod(Opcodes.ACC_PUBLIC | Opcodes.ACC_STATIC, "call", plan.desc, null, null);
    m.visitCode();
    Type[] args = Type.getArgumentTypes(plan.desc);
    int slot = 0;
    int first = 0;
    if (plan.viaShadow) {
      m.visitVarInsn(Opcodes.ALOAD, 0);
      m.visitMethodInsn(Opcodes.INVOKEINTERFACE, "org/robolectric/internal/bytecode/ShadowedObject",
          "$$robo$getData", "()Ljava/lang/Object;", true);
      m.visitTypeInsn(Opcodes.CHECKCAST, plan.calleeOwner);
      slot = 1;
      first = 1;
    }
    for (int i = first; i < args.length; i++) {
      m.visitVarInsn(args[i].getOpcode(Opcodes.ILOAD), slot);
      slot += args[i].getSize();
    }
    if (plan.viaShadow) {
      String shadowDesc = "(" + plan.desc.substring(plan.desc.indexOf(';') + 1);
      m.visitMethodInsn(Opcodes.INVOKEVIRTUAL, plan.calleeOwner, plan.calleeName, shadowDesc, false);
    } else {
      m.visitMethodInsn(Opcodes.INVOKESTATIC, plan.calleeOwner, plan.calleeName, plan.desc, false);
    }
    m.visitInsn(Type.getReturnType(plan.desc).getOpcode(Opcodes.IRETURN));
    m.visitMaxs(0, 0);
    m.visitEnd();
    w.visitEnd();
    return w.toByteArray();
  }

  // RobolectricInternals is one of the classes every sandbox acquires (its own copy, into which
  // Sandbox.configure injects the ClassHandler): ask the copy of the loader the class came from.
  private static ClassLoader finderLoader;
  private static java.lang.reflect.Method finder;

  private static java.lang.reflect.Method finder(ClassLoader loader) throws ReflectiveOperationException {
    if (loader != finderLoader || finder == null) {
      finder = Class.forName(RobolectricInternals.class.getName(), false, loader)
          .getMethod("findShadowMethodHandle", Class.class, String.class, MethodType.class, boolean.class, boolean.class);
      finderLoader = loader;
    }
    return finder;
  }

  public static String summary() {
    return "direct calls: " + (ENABLED ? (ready ? "on" : "not yet") : "off")
        + " · " + rewrittenMethods + " delegators rewritten · decided: original " + original
        + " · native binding " + nativeBinding + " · static shadow " + staticShadow
        + " · instance shadow " + instanceShadow
        + " · invokedynamic " + indy + (indy > 0 ? " [" + indyNames + "]" : "") + (failed > 0 ? " · failed " + failed + " (first: " + firstFailure + ")" : "");
  }
}
