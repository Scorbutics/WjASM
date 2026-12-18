package org.robolectric.internal.bytecode;

import java.util.ArrayList;
import java.util.List;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Handle;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;
import org.objectweb.asm.tree.AbstractInsnNode;
import org.objectweb.asm.tree.FrameNode;
import org.objectweb.asm.tree.InsnList;
import org.objectweb.asm.tree.InsnNode;
import org.objectweb.asm.tree.InvokeDynamicInsnNode;
import org.objectweb.asm.tree.JumpInsnNode;
import org.objectweb.asm.tree.LabelNode;
import org.objectweb.asm.tree.LdcInsnNode;
import org.objectweb.asm.tree.FieldInsnNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;
import org.objectweb.asm.tree.VarInsnNode;

/**
 * motu browser patch, applied by SandboxClassLoader to every class it defines. Three jobs:
 *
 * <p>1. CheerpJ 5 reads constant-pool entry 0 as a real entry where the class file uses it to mean
 * "absent": an InnerClasses entry's outer_class_info_index (anonymous and local classes) and
 * EnclosingMethod's method_index (a class created in an initializer). Reflection on such a class
 * (getSimpleName, getModifiers, getEnclosingClass, getDeclaringClass, getEnclosingMethod,
 * getCanonicalName, and the JDK's method-handle code that calls them) then reads past the constant
 * pool: garbage strings, a wrong class, or a hang. The fix drops exactly those two encodings. Such a
 * class then reflects as top-level (its simple name is its binary name after the package); its code
 * and every other attribute are untouched.
 *
 * <p>2. With -Dmotu.countNatives, a probe before every native-binding call (MotuNativeCount).
 *
 * <p>3. Direct calls (MotuDirect). The framework jar is instrumented ahead of time: every android.*
 * method is a delegator — load the arguments, invokedynamic, return — whose target is a chain of
 * MethodHandles, ~28 µs a call on CheerpJ. Each delegator gets a prologue that asks MotuDirect once
 * (cached in a static byte field) and then calls the original body, or the native binding, directly
 * when Robolectric's own lookup says nothing else is involved, or a shadow method (static, or an
 * instance shadow reached through the object's shadow field) through a generated stub; otherwise it falls through to the invokedynamic, unchanged. The prologue reuses the delegator's own argument loads; every branch
 * target holds the method's initial locals and one int, so its frames are written here, not computed
 * (computing them would load classes from inside the class loader).
 */
public final class MotuClassFix {
  public static long fixed;
  // Spike copy (spikes/wasm-jvm): job 1 is a CheerpJ workaround. A JVM that reads the constant pool
  // right does not need it, and it breaks Robolectric's teardown there (SystemServiceRegistry's
  // fetchers, anonymous classes, then reflect as top-level: "did not recognize serviceFetcher class
  // name android.app.SystemServiceRegistry$44"). -Dmotu.classfix.inner=false keeps those attributes.
  static final boolean INNER = !"false".equals(System.getProperty("motu.classfix.inner"));

  private static final String IDS = "org/robolectric/internal/bytecode/InvokeDynamicSupport";
  private static final String DIRECT = "org/robolectric/internal/bytecode/MotuDirect";

  public static byte[] fix(byte[] bytes) {
    ClassReader reader = new ClassReader(bytes);
    boolean[] changed = {false};
    boolean count = MotuNativeCount.ON;
    boolean direct = MotuDirect.ENABLED;
    boolean isInterface = (reader.getAccess() & Opcodes.ACC_INTERFACE) != 0;
    String owner = reader.getClassName();
    List<String> fields = new ArrayList<>();
    // Copies the constant pool and untouched method bodies as-is; the native-call probe needs one
    // more stack slot, and a rewritten delegator sets its own.
    ClassWriter writer = new ClassWriter(reader, count ? ClassWriter.COMPUTE_MAXS : 0);
    reader.accept(
        new ClassVisitor(Opcodes.ASM9, writer) {
          @Override
          public MethodVisitor visitMethod(
              int access, String name, String descriptor, String signature, String[] exceptions) {
            MethodVisitor mv = super.visitMethod(access, name, descriptor, signature, exceptions);
            if (count) mv = countingNatives(mv, reader, changed);
            boolean candidate = direct && !isInterface && !name.startsWith("<") && !name.startsWith("$$robo$$")
                && (access & (Opcodes.ACC_ABSTRACT | Opcodes.ACC_NATIVE)) == 0;
            if (!candidate) return mv;
            MethodVisitor out = mv;
            return new MethodNode(Opcodes.ASM9, access, name, descriptor, signature, exceptions) {
              @Override
              public void visitEnd() {
                String field = "$$motu$direct" + fields.size();
                if (rewriteDelegator(owner, this, field)) {
                  fields.add(field);
                  changed[0] = true;
                }
                accept(out);
              }
            };
          }

          @Override
          public void visitOuterClass(String owner, String name, String descriptor) {
            if (name == null && INNER) changed[0] = true;
            else super.visitOuterClass(owner, name, descriptor);
          }

          @Override
          public void visitInnerClass(String name, String outerName, String innerName, int access) {
            if (outerName == null && INNER) changed[0] = true;
            else super.visitInnerClass(name, outerName, innerName, access);
          }

          @Override
          public void visitEnd() {
            for (String f : fields) {
              super.visitField(Opcodes.ACC_PRIVATE | Opcodes.ACC_STATIC | Opcodes.ACC_SYNTHETIC, f, "B", null, null)
                  .visitEnd();
            }
            super.visitEnd();
          }
        },
        0);
    if (!changed[0]) return bytes;
    fixed++;
    if (!fields.isEmpty()) MotuDirect.rewrittenMethods += fields.size();
    return writer.toByteArray();
  }

  private static MethodVisitor countingNatives(MethodVisitor mv, ClassReader reader, boolean[] changed) {
    return new MethodVisitor(Opcodes.ASM9, mv) {
      @Override
      public void visitMethodInsn(int op, String owner, String m, String d, boolean itf) {
        // A framework native, bound by the native runtime's JNI_OnLoad (Paint.nSetColor ->
        // $$robo$$nSetColor$nativeBinding), or a nativeruntime *Natives method (older SDKs).
        boolean framework = m.endsWith("$nativeBinding");
        if (framework
            || (op == Opcodes.INVOKESTATIC
                && owner.startsWith("org/robolectric/nativeruntime/")
                && owner.endsWith("Natives"))) {
          changed[0] = true;
          MotuNativeCount.rewrote(reader.getClassName());
          super.visitLdcInsn(framework
              ? owner.substring(owner.lastIndexOf('/') + 1) + "." + m.substring(7, m.length() - 14) + d
              : owner.substring(30) + "." + m);
          super.visitMethodInsn(Opcodes.INVOKESTATIC,
              "org/robolectric/internal/bytecode/MotuNativeCount", "hit", "(Ljava/lang/String;)V", false);
        }
        super.visitMethodInsn(op, owner, m, d, itf);
      }
    };
  }

  /** A delegator is exactly: argument loads, invokedynamic (Robolectric's bootstrap), return. */
  static boolean rewriteDelegator(String owner, MethodNode m, String field) {
    if (m.tryCatchBlocks != null && !m.tryCatchBlocks.isEmpty()) return false;
    List<AbstractInsnNode> real = new ArrayList<>();
    for (AbstractInsnNode n = m.instructions.getFirst(); n != null; n = n.getNext()) {
      if (n.getOpcode() >= 0) real.add(n);
      else if (n instanceof FrameNode) return false;
    }
    if (real.size() < 2) return false;
    AbstractInsnNode ret = real.get(real.size() - 1);
    AbstractInsnNode last = real.get(real.size() - 2);
    if (ret.getOpcode() < Opcodes.IRETURN || ret.getOpcode() > Opcodes.RETURN) return false;
    if (!(last instanceof InvokeDynamicInsnNode)) return false;
    InvokeDynamicInsnNode indy = (InvokeDynamicInsnNode) last;
    if (!IDS.equals(indy.bsm.getOwner())
        || !(indy.bsm.getName().equals("bootstrap") || indy.bsm.getName().equals("bootstrapStatic"))
        || indy.bsmArgs.length != 2
        || !(indy.bsmArgs[0] instanceof Handle)
        || !(indy.bsmArgs[1] instanceof Integer)) {
      return false;
    }
    List<VarInsnNode> loads = new ArrayList<>();
    for (int i = 0; i < real.size() - 2; i++) {
      AbstractInsnNode n = real.get(i);
      if (!(n instanceof VarInsnNode) || n.getOpcode() < Opcodes.ILOAD || n.getOpcode() > Opcodes.ALOAD) {
        return false;
      }
      loads.add((VarInsnNode) n);
    }
    Handle original = (Handle) indy.bsmArgs[0];
    boolean isStatic = original.getTag() == Opcodes.H_INVOKESTATIC;
    boolean isNative = ((Integer) indy.bsmArgs[1]) == 1;
    if (!owner.equals(original.getOwner())) return false;

    InsnList pre = new InsnList();
    LabelNode known = new LabelNode();
    LabelNode notOriginal = new LabelNode();
    LabelNode viaIndy = new LabelNode();
    Object[] oneInt = {Opcodes.INTEGER};
    // Outcome 4: a shadow method, called through a stub class with this
    // fixed name that the sandbox loader generates on first use (MotuDirect.stubBytes). CheerpJ
    // resolves the reference when the branch first runs, after decide() has said where it goes.
    String stub = owner + "$$motu$" + field.substring("$$motu$".length());

    pre.add(new FieldInsnNode(Opcodes.GETSTATIC, owner, field, "B"));
    pre.add(new InsnNode(Opcodes.DUP));
    pre.add(new JumpInsnNode(Opcodes.IFNE, known));
    pre.add(new InsnNode(Opcodes.POP));
    pre.add(new LdcInsnNode(Type.getObjectType(owner)));
    pre.add(new LdcInsnNode(indy.name));
    pre.add(new LdcInsnNode(original.getDesc()));
    pre.add(new InsnNode(isStatic ? Opcodes.ICONST_1 : Opcodes.ICONST_0));
    pre.add(new InsnNode(isNative ? Opcodes.ICONST_1 : Opcodes.ICONST_0));
    pre.add(new LdcInsnNode(stub.replace('/', '.')));
    pre.add(new MethodInsnNode(Opcodes.INVOKESTATIC, DIRECT, "decide",
        "(Ljava/lang/Class;Ljava/lang/String;Ljava/lang/String;ZZLjava/lang/String;)B", false));
    pre.add(new InsnNode(Opcodes.DUP));
    pre.add(new FieldInsnNode(Opcodes.PUTSTATIC, owner, field, "B"));
    pre.add(known);
    pre.add(new FrameNode(Opcodes.F_SAME1, 0, null, 1, oneInt));

    pre.add(new InsnNode(Opcodes.DUP));
    pre.add(new InsnNode(Opcodes.ICONST_1));
    pre.add(new JumpInsnNode(Opcodes.IF_ICMPNE, notOriginal));
    pre.add(new InsnNode(Opcodes.POP));
    addCall(pre, loads, owner, original.getName(), original.getDesc(), isStatic, ret.getOpcode());

    pre.add(notOriginal);
    pre.add(new FrameNode(Opcodes.F_SAME1, 0, null, 1, oneInt));
    if (isNative) {
      LabelNode notNative = new LabelNode();
      pre.add(new InsnNode(Opcodes.DUP));
      pre.add(new InsnNode(Opcodes.ICONST_2));
      pre.add(new JumpInsnNode(Opcodes.IF_ICMPNE, notNative));
      pre.add(new InsnNode(Opcodes.POP));
      addCall(pre, loads, owner, ShadowConstants.ROBO_PREFIX + indy.name + "$nativeBinding",
          original.getDesc(), isStatic, ret.getOpcode());
      pre.add(notNative);
      pre.add(new FrameNode(Opcodes.F_SAME1, 0, null, 1, oneInt));
    }
    // The stub is static; for an instance method the receiver is its first argument (the loads
    // already begin with aload_0).
    String stubDesc = isStatic ? original.getDesc() : "(L" + owner + ";" + original.getDesc().substring(1);
    pre.add(new InsnNode(Opcodes.DUP));
    pre.add(new InsnNode(Opcodes.ICONST_4));
    pre.add(new JumpInsnNode(Opcodes.IF_ICMPNE, viaIndy));
    pre.add(new InsnNode(Opcodes.POP));
    for (VarInsnNode l : loads) pre.add(new VarInsnNode(l.getOpcode(), l.var));
    pre.add(new MethodInsnNode(Opcodes.INVOKESTATIC, stub, "call", stubDesc, false));
    pre.add(new InsnNode(ret.getOpcode()));
    pre.add(viaIndy);
    pre.add(new FrameNode(Opcodes.F_SAME1, 0, null, 1, oneInt));
    pre.add(new InsnNode(Opcodes.POP));

    m.instructions.insert(pre);
    // The prologue needs 6 slots for decide's arguments over the cached byte (7), then the
    // delegator's own loads.
    m.maxStack = Math.max(m.maxStack, 7);
    return true;
  }

  private static void addCall(InsnList to, List<VarInsnNode> loads, String owner, String name, String desc,
      boolean isStatic, int returnOpcode) {
    for (VarInsnNode l : loads) to.add(new VarInsnNode(l.getOpcode(), l.var));
    to.add(new MethodInsnNode(isStatic ? Opcodes.INVOKESTATIC : Opcodes.INVOKESPECIAL, owner, name, desc, false));
    to.add(new InsnNode(returnOpcode));
  }

  private MotuClassFix() {}
}
