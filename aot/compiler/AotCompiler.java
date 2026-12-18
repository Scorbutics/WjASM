// The AOT compiler of spikes/wasm-jvm/AOT.md, first version: Java bytecode to C++ against HotSpot's
// Zero (cpu/zero/aot_zero.hpp), one function per method, compiled by emcc into java.wasm.
//
//   java -cp asm.jar:asm-tree.jar:asm-analysis.jar:. AotCompiler --jdk <image> --cp <jars and dirs>
//        --methods <list> --out <dir> [--per-file N]
//
// The list holds one method per line, "holder.name(signature)" (internal names), or "holder.*"; a
// zero.profile file works as is (its counts are skipped). Output: aotgen_<n>.cpp and aotgen_table.cpp.
//
// How it compiles (Shark's design, in C++): ASM's analyzer gives the type of every local and stack slot
// at every bytecode; each (slot, type) is a C variable; each bytecode is the C++ that the interpreter's
// case does, on those variables. The interpreter frame is built at entry and receives the state where
// the VM can look: oops before anything that may GC, everything at calls (arguments) and bail-outs.
// What the compiler does not cover bails out to the interpreter at that bytecode (aot_bail).
import org.objectweb.asm.*;
import org.objectweb.asm.tree.*;
import org.objectweb.asm.tree.analysis.*;

import java.io.*;
import java.net.URI;
import java.nio.file.*;
import java.util.*;
import java.util.jar.*;

public class AotCompiler {

  // ------------------------------------------------------------------------------------------
  // Class files: the JDK image's modules (jrt), then jars and directories in order.

  static final class Classes {
    final FileSystem jrt;
    final List<Path> modules = new ArrayList<>();
    final List<Object> path = new ArrayList<>();  // JarFile or Path

    Classes(String jdk, String cp) throws IOException {
      jrt = FileSystems.newFileSystem(URI.create("jrt:/"), Map.of("java.home", jdk));
      try (DirectoryStream<Path> ds = Files.newDirectoryStream(jrt.getPath("/modules"))) {
        for (Path p : ds) modules.add(p);
      }
      for (String e : cp.split(":")) {
        if (e.isEmpty()) continue;
        File f = new File(e);
        if (!f.exists()) continue;
        if (f.isDirectory()) path.add(f.toPath()); else path.add(new JarFile(f));
      }
    }

    byte[] read(String internalName) throws IOException {
      String file = internalName + ".class";
      for (Path m : modules) {
        Path p = m.resolve(file);
        if (Files.exists(p)) return Files.readAllBytes(p);
      }
      for (Object o : path) {
        if (o instanceof JarFile jf) {
          JarEntry je = jf.getJarEntry(file);
          if (je != null) try (InputStream in = jf.getInputStream(je)) { return in.readAllBytes(); }
        } else {
          Path p = ((Path) o).resolve(file);
          if (Files.exists(p)) return Files.readAllBytes(p);
        }
      }
      return null;
    }
  }

  // ------------------------------------------------------------------------------------------
  // The raw Code attribute: bytecode offsets (ASM's tree has none), dimensions, the guard's hash.

  static final class RawCode {
    byte[] code;
    int[] tags;  // the class's constant pool tags
    int maxStack, maxLocals;
    int[] bcis;  // the bci of each instruction, in order
  }

  static Map<String, RawCode> rawCode(byte[] b) {
    DataInputStream in = new DataInputStream(new ByteArrayInputStream(b));
    Map<String, RawCode> out = new HashMap<>();
    try {
      in.readInt(); in.readUnsignedShort(); in.readUnsignedShort();
      int n = in.readUnsignedShort();
      String[] utf8 = new String[n];
      int[] tags = new int[n];
      for (int i = 1; i < n; i++) {
        int tag = in.readUnsignedByte();
        tags[i] = tag;
        switch (tag) {
          case 1 -> utf8[i] = in.readUTF();
          case 3, 4 -> in.readInt();
          case 5, 6 -> { in.readLong(); i++; }
          case 7, 8, 16, 19, 20 -> in.readUnsignedShort();
          case 9, 10, 11, 12, 17, 18 -> in.readInt();
          case 15 -> { in.readUnsignedByte(); in.readUnsignedShort(); }
          default -> throw new IOException("constant pool tag " + tag);
        }
      }
      in.readUnsignedShort(); in.readUnsignedShort(); in.readUnsignedShort();
      int ni = in.readUnsignedShort();
      for (int i = 0; i < ni; i++) in.readUnsignedShort();
      int nf = in.readUnsignedShort();
      for (int i = 0; i < nf; i++) { in.readUnsignedShort(); in.readUnsignedShort(); in.readUnsignedShort(); skipAttributes(in); }
      int nm = in.readUnsignedShort();
      for (int i = 0; i < nm; i++) {
        in.readUnsignedShort();
        String name = utf8[in.readUnsignedShort()], desc = utf8[in.readUnsignedShort()];
        int na = in.readUnsignedShort();
        for (int a = 0; a < na; a++) {
          String an = utf8[in.readUnsignedShort()];
          int len = in.readInt();
          if (an.equals("Code")) {
            RawCode rc = new RawCode();
            rc.tags = tags;
            rc.maxStack = in.readUnsignedShort();
            rc.maxLocals = in.readUnsignedShort();
            rc.code = new byte[in.readInt()];
            in.readFully(rc.code);
            in.skipNBytes(len - 8 - rc.code.length);
            List<Integer> bcis = new ArrayList<>();
            for (int pc = 0; pc < rc.code.length; pc += insnLength(rc.code, pc)) bcis.add(pc);
            rc.bcis = bcis.stream().mapToInt(Integer::intValue).toArray();
            out.put(name + desc, rc);
          } else {
            in.skipNBytes(len);
          }
        }
      }
    } catch (IOException e) {
      throw new UncheckedIOException(e);
    }
    return out;
  }

  static void skipAttributes(DataInputStream in) throws IOException {
    int na = in.readUnsignedShort();
    for (int a = 0; a < na; a++) { in.readUnsignedShort(); in.skipNBytes(in.readInt()); }
  }

  static int u1(byte[] c, int i) { return c[i] & 0xff; }
  static int s4(byte[] c, int i) { return (u1(c, i) << 24) | (u1(c, i + 1) << 16) | (u1(c, i + 2) << 8) | u1(c, i + 3); }

  static int insnLength(byte[] c, int pc) {
    int op = u1(c, pc);
    if (op == 0xaa) { int p = (pc + 4) & ~3; int lo = s4(c, p + 4), hi = s4(c, p + 8); return p - pc + 12 + 4 * (hi - lo + 1); }
    if (op == 0xab) { int p = (pc + 4) & ~3; return p - pc + 8 + 8 * s4(c, p + 4); }
    if (op == 0xc4) return u1(c, pc + 1) == 0x84 ? 6 : 4;
    if (op <= 0x0f) return 1;
    if (op == 0x10) return 2;
    if (op == 0x11) return 3;
    if (op == 0x12) return 2;
    if (op == 0x13 || op == 0x14) return 3;
    if (op <= 0x19) return 2;
    if (op <= 0x35) return 1;
    if (op <= 0x3a) return 2;
    if (op <= 0x83) return 1;
    if (op == 0x84) return 3;
    if (op <= 0x98) return 1;
    if (op <= 0xa8) return 3;
    if (op == 0xa9) return 2;
    if (op <= 0xb1) return 1;
    if (op <= 0xb8) return 3;
    if (op == 0xb9 || op == 0xba) return 5;
    if (op == 0xbb) return 3;
    if (op == 0xbc) return 2;
    if (op == 0xbd) return 3;
    if (op == 0xbe || op == 0xbf) return 1;
    if (op == 0xc0 || op == 0xc1) return 3;
    if (op == 0xc2 || op == 0xc3) return 1;
    if (op == 0xc5) return 4;
    if (op == 0xc6 || op == 0xc7) return 3;
    if (op == 0xc8 || op == 0xc9) return 5;
    throw new IllegalArgumentException("opcode " + op + " at " + pc);
  }

  // Must match Aot::bytecode_hash and stable_operands in aot_zero.cpp.
  static boolean stableOperands(int op) {
    return op == 0xc0 || op == 0xc1 || op == 0xbb || op == 0xbd || op == 0xc5 || op == 0x10 || op == 0x11 || op == 0xbc || (op >= 0x15 && op <= 0x19) || (op >= 0x36 && op <= 0x3a)
        || op == 0x84 || op == 0xa9 || op == 0xc4 || op == 0xaa || op == 0xab || (op >= 0x99 && op <= 0xa8)
        || op == 0xc6 || op == 0xc7 || op == 0xc8 || op == 0xc9;
  }

  static int fnv(int h, int b) { return (h ^ (b & 0xff)) * 16777619; }

  static int bytecodeHash(RawCode rc) {
    int h = (int) 2166136261L;
    for (int bci : rc.bcis) {
      int op = u1(rc.code, bci), len = insnLength(rc.code, bci);
      h = fnv(h, op);
      boolean ldc = false;
      if (op == 0x12 || op == 0x13 || op == 0x14) {  // the rewriter leaves ldc of numbers and classes alone
        int idx = op == 0x12 ? u1(rc.code, bci + 1) : (u1(rc.code, bci + 1) << 8) | u1(rc.code, bci + 2);
        int tag = rc.tags[idx];
        ldc = tag == 3 || tag == 4 || tag == 5 || tag == 6 || tag == 7;
      }
      if (stableOperands(op) || ldc) for (int i = 1; i < len; i++) h = fnv(h, rc.code[bci + i]);
    }
    return h;
  }

  // ------------------------------------------------------------------------------------------
  // One method.

  static final class Rejected extends Exception {
    Rejected(String why) { super(why); }
  }

  // Signature-polymorphic methods (JVMS 2.9.3): native varargs methods of MethodHandle and VarHandle.
  static java.util.function.BiPredicate<String, String> SIG_POLY = (o, n) -> false;

  static final class MethodCompiler {
    final String owner;
    final MethodNode mn;
    final RawCode rc;
    final String fn;
    final StringBuilder out = new StringBuilder();
    Frame<BasicValue>[] frames;
    final Map<LabelNode, Integer> labelBci = new HashMap<>();
    final int[] insnBci;           // per instruction index; -1 for pseudo-instructions
    final Set<Integer> targets = new TreeSet<>();
    final Set<String> vars = new TreeSet<>();
    final Map<Integer, Integer> handlerInsn = new TreeMap<>();  // handler bci -> instruction index
    final List<int[]> ranges = new ArrayList<>();               // [start, end) of each try block
    int bails;
    boolean inObjectInit;

    MethodCompiler(String owner, MethodNode mn, RawCode rc, String fn) throws Rejected {
      this.owner = owner; this.mn = mn; this.rc = rc; this.fn = fn;
      insnBci = new int[mn.instructions.size()];
      int real = 0;
      List<LabelNode> pending = new ArrayList<>();
      for (int i = 0; i < mn.instructions.size(); i++) {
        AbstractInsnNode n = mn.instructions.get(i);
        if (n.getOpcode() < 0) {
          insnBci[i] = -1;
          if (n instanceof LabelNode ln) pending.add(ln);
          continue;
        }
        if (real >= rc.bcis.length) throw new Rejected("instruction count");
        insnBci[i] = rc.bcis[real++];
        for (LabelNode ln : pending) labelBci.put(ln, insnBci[i]);
        pending.clear();
      }
      if (real != rc.bcis.length) throw new Rejected("instruction count " + real + " vs " + rc.bcis.length);
      for (LabelNode ln : pending) labelBci.put(ln, rc.code.length);
    }

    int bci(LabelNode l) { return labelBci.get(l); }

    int insnOf(int bci) {
      for (int i = 0; i < insnBci.length; i++) if (insnBci[i] == bci) return i;
      throw new IllegalStateException("no instruction at " + bci);
    }

    boolean covered(int bci) {
      for (int[] r : ranges) if (r[0] <= bci && bci < r[1]) return true;
      return false;
    }

    // ---- kinds, variables, slots

    static char kind(BasicValue v) {
      if (v == null || v.getType() == null) return 0;
      if (v == BasicValue.RETURNADDRESS_VALUE) return 'r';
      return switch (v.getType().getSort()) {
        case Type.INT, Type.BOOLEAN, Type.BYTE, Type.CHAR, Type.SHORT -> 'i';
        case Type.FLOAT -> 'f';
        case Type.LONG -> 'l';
        case Type.DOUBLE -> 'd';
        default -> 'a';
      };
    }

    static char kind(Type t) {
      return switch (t.getSort()) {
        case Type.INT, Type.BOOLEAN, Type.BYTE, Type.CHAR, Type.SHORT -> 'i';
        case Type.FLOAT -> 'f';
        case Type.LONG -> 'l';
        case Type.DOUBLE -> 'd';
        case Type.VOID -> 'v';
        default -> 'a';
      };
    }

    static String ctype(char k) {
      return switch (k) { case 'i' -> "jint"; case 'f' -> "jfloat"; case 'l' -> "jlong"; case 'd' -> "jdouble"; default -> "oop"; };
    }

    static String suffix(char k) {
      return switch (k) { case 'i' -> "int"; case 'f' -> "float"; case 'l' -> "long"; case 'd' -> "double"; default -> "oop"; };
    }

    static int size(char k) { return k == 'l' || k == 'd' ? 2 : 1; }

    String local(int n, char k) { String v = "l" + n + "_" + k; vars.add(v); return v; }
    String slot(int s, char k) { String v = "s" + s + "_" + k; vars.add(v); return v; }

    // Address of local n / stack slot s, for a value of kind k (8-byte values sit at the lower slot).
    static String localAddr(int n, char k) { return "(f.locals - " + (size(k) == 2 ? n + 1 : n) + ")"; }
    static String slotAddr(int s, char k) { return "(tos0 - " + (size(k) == 2 ? s + 1 : s) + ")"; }

    // The stack of a frame: per value, its slot and kind.
    record SV(int slot, char kind) {}

    static List<SV> stack(Frame<BasicValue> f) {
      List<SV> l = new ArrayList<>();
      int s = 0;
      for (int i = 0; i < f.getStackSize(); i++) {
        BasicValue v = f.getStack(i);
        char k = kind(v);
        l.add(new SV(s, k));
        s += v.getSize();
      }
      return l;
    }

    static int depth(Frame<BasicValue> f) {
      int s = 0;
      for (int i = 0; i < f.getStackSize(); i++) s += f.getStack(i).getSize();
      return s;
    }

    // ---- writing the state to the frame and reading it back

    void storeRefs(Frame<BasicValue> f, int stackValues, StringBuilder b) {
      for (int n = 0; n < f.getLocals(); n++) {
        if (kind(f.getLocal(n)) == 'a') b.append(" aot_store_oop(").append(localAddr(n, 'a')).append(", ").append(local(n, 'a')).append(");");
      }
      List<SV> st = stack(f);
      for (int i = 0; i < Math.min(stackValues, st.size()); i++) {
        SV v = st.get(i);
        if (v.kind == 'a') b.append(" aot_store_oop(").append(slotAddr(v.slot, 'a')).append(", ").append(slot(v.slot, 'a')).append(");");
      }
    }

    void loadRefs(Frame<BasicValue> f, int stackValues, StringBuilder b) {
      for (int n = 0; n < f.getLocals(); n++) {
        if (kind(f.getLocal(n)) == 'a') b.append(" ").append(local(n, 'a')).append(" = aot_load_oop(").append(localAddr(n, 'a')).append(");");
      }
      List<SV> st = stack(f);
      for (int i = 0; i < Math.min(stackValues, st.size()); i++) {
        SV v = st.get(i);
        if (v.kind == 'a') b.append(" ").append(slot(v.slot, 'a')).append(" = aot_load_oop(").append(slotAddr(v.slot, 'a')).append(");");
      }
    }

    // Before a VM call: the oops, and the frame's top of stack (the VM reads a callee's receiver from there).
    String saveRefs(Frame<BasicValue> f) {
      StringBuilder b = new StringBuilder();
      storeRefs(f, Integer.MAX_VALUE, b);
      return b.append(" f.istate->set_stack(tos0 - ").append(depth(f)).append(");").toString();
    }
    String restoreRefs(Frame<BasicValue> f) { StringBuilder b = new StringBuilder(); loadRefs(f, Integer.MAX_VALUE, b); return b.toString(); }

    String saveAll(Frame<BasicValue> f, boolean withLocals) {
      StringBuilder b = new StringBuilder();
      if (withLocals) {
        for (int n = 0; n < f.getLocals(); n++) {
          char k = kind(f.getLocal(n));
          if (k == 0 || k == 'r') continue;
          b.append(" aot_store_").append(suffix(k)).append("(").append(localAddr(n, k)).append(", ").append(local(n, k)).append(");");
          if (size(k) == 2) n++;
        }
      } else {
        for (int n = 0; n < f.getLocals(); n++) {
          if (kind(f.getLocal(n)) == 'a') b.append(" aot_store_oop(").append(localAddr(n, 'a')).append(", ").append(local(n, 'a')).append(");");
        }
      }
      for (SV v : stack(f)) {
        b.append(" aot_store_").append(suffix(v.kind)).append("(").append(slotAddr(v.slot, v.kind)).append(", ").append(slot(v.slot, v.kind)).append(");");
      }
      return b.append(" f.istate->set_stack(tos0 - ").append(depth(f)).append(");").toString();
    }

    // An exception is pending at bci; the frame already holds this point's oops.
    String raise(int bci) {
      if (covered(bci)) return "{ exc_bci = " + bci + "; goto EXC; }";
      return "return aot_return_exception(f);";
    }

    // Throw an implicit exception: write the oops first (the throw allocates), then dispatch.
    String throwing(Frame<BasicValue> fb, int bci, String call) {
      return "{" + saveRefs(fb) + " " + call + "; " + raise(bci) + " }";
    }

    // A jump, with a safepoint poll when it goes backwards (the state is the target's).
    String jump(int from, LabelNode target) {
      int t = bci(target);
      targets.add(t);
      if (t > from) return "goto L" + t + ";";
      Frame<BasicValue> ft = frames[insnOf(t)];
      return "{ if (aot_poll_armed(thread)) {" + saveRefs(ft) + " if (!aot_poll_slow(f, " + t + ", tos0 - " + depth(ft) + ")) "
          + raise(t) + restoreRefs(ft) + " } goto L" + t + "; }";
    }

    String bail(Frame<BasicValue> fb, int bci) {
      bails++;
      return "{" + saveAll(fb, true) + " return aot_bail(f, " + bci + ", tos0 - " + depth(fb) + "); }";
    }

    // ---- the method

    String compile() throws Rejected, AnalyzerException {
      if (rc.code.length > MAX_BYTES) throw new Rejected("larger than --max-bytes");
      if ((mn.access & (Opcodes.ACC_SYNCHRONIZED | Opcodes.ACC_NATIVE | Opcodes.ACC_ABSTRACT)) != 0) throw new Rejected("synchronized, native or abstract");
      if (owner.equals("java/lang/Object") && mn.name.equals("<init>")) throw new Rejected("Object.<init> (finalizer registration)");
      for (AbstractInsnNode n : mn.instructions) {
        if (n.getOpcode() == Opcodes.JSR || n.getOpcode() == Opcodes.RET) throw new Rejected("jsr/ret");
      }
      frames = new Analyzer<>(new BasicInterpreter()).analyze(owner, mn);
      for (TryCatchBlockNode t : mn.tryCatchBlocks) {
        ranges.add(new int[] { bci(t.start), bci(t.end) });
        int h = bci(t.handler);
        handlerInsn.put(h, insnOf(h));
        targets.add(h);
      }
      StringBuilder body = new StringBuilder();
      for (int i = 0; i < mn.instructions.size(); i++) {
        AbstractInsnNode n = mn.instructions.get(i);
        if (n.getOpcode() < 0 || frames[i] == null) continue;
        int bci = insnBci[i];
        body.append("L").append(bci).append(":\n");
        String code = insn(n, frames[i], bci);
        body.append("  ").append(code).append("\n");
      }
      // the function
      StringBuilder fnText = new StringBuilder();
      fnText.append("// ").append(owner).append('.').append(mn.name).append(mn.desc).append('\n');
      fnText.append("static int ").append(fn).append("(Method* m, intptr_t, JavaThread* thread) {\n");
      int params = (mn.access & Opcodes.ACC_STATIC) == 0 ? 1 : 0;
      for (Type t : Type.getArgumentTypes(mn.desc)) params += t.getSize();
      fnText.append("  AotFrame f;\n  if (!aot_enter_k(f, m, thread, ").append(rc.maxLocals - params).append(", ").append(rc.maxLocals)
          .append(", ").append(rc.maxStack).append(")) return 0;\n");
      int monitors = 0;
      for (AbstractInsnNode x : mn.instructions) if (x.getOpcode() == Opcodes.MONITORENTER) monitors++;
      if (monitors > 0) fnText.append("  if (!aot_add_monitors(f, ").append(Math.min(monitors, 4)).append(")) return aot_return_exception(f);\n");
      fnText.append("  intptr_t* const tos0 = f.istate->stack();\n");
      fnText.append("  int exc_bci = 0; (void) exc_bci;\n");
      // arguments
      StringBuilder entry = new StringBuilder();
      int n = 0;
      if ((mn.access & Opcodes.ACC_STATIC) == 0) { entry.append("  ").append(local(0, 'a')).append(" = aot_load_oop(").append(localAddr(0, 'a')).append(");\n"); n = 1; }
      for (Type t : Type.getArgumentTypes(mn.desc)) {
        char k = kind(t);
        entry.append("  ").append(local(n, k)).append(" = aot_load_").append(suffix(k)).append("(").append(localAddr(n, k)).append(");\n");
        n += t.getSize();
      }
      for (String v : vars) {
        char k = v.charAt(v.length() - 1);
        fnText.append("  ").append(ctype(k)).append(' ').append(v).append(k == 'a' ? " = nullptr;" : " = 0;").append('\n');
      }
      fnText.append(entry);
      // labels that nothing reaches would warn; only targets get one
      String b = body.toString();
      StringBuilder kept = new StringBuilder();
      for (String line : b.split("\n")) {
        if (line.matches("L\\d+:")) {
          int t = Integer.parseInt(line.substring(1, line.length() - 1));
          if (!targets.contains(t)) continue;
        }
        kept.append(line).append('\n');
      }
      fnText.append(kept);
      fnText.append("  ShouldNotReachHere();\n  return 0;\n");
      if (!ranges.isEmpty()) {
        fnText.append("EXC:\n  {\n    oop ex = nullptr;\n    int h = aot_handler(f, exc_bci, &ex);\n    if (h < 0) return aot_return_exception(f);\n    switch (h) {\n");
        for (Map.Entry<Integer, Integer> e : handlerInsn.entrySet()) {
          Frame<BasicValue> fh = frames[e.getValue()];
          if (fh == null) continue;
          fnText.append("      case ").append(e.getKey()).append(": {");
          for (int l = 0; l < fh.getLocals(); l++) {
            if (kind(fh.getLocal(l)) == 'a') fnText.append(' ').append(local(l, 'a')).append(" = aot_load_oop(").append(localAddr(l, 'a')).append(");");
          }
          fnText.append(' ').append(slot(0, 'a')).append(" = ex; goto L").append(e.getKey()).append("; }\n");
        }
        fnText.append("    }\n    ShouldNotReachHere();\n    return 0;\n  }\n");
      }
      fnText.append("}\n");
      // variables used only in EXC were added late: declare them too
      String text = fnText.toString();
      StringBuilder decl = new StringBuilder();
      for (String v : vars) {
        if (!text.contains(ctype(v.charAt(v.length() - 1)) + " " + v + " =")) {
          char k = v.charAt(v.length() - 1);
          decl.append("  ").append(ctype(k)).append(' ').append(v).append(k == 'a' ? " = nullptr;" : " = 0;").append('\n');
        }
      }
      if (decl.length() > 0) text = text.replace("  int exc_bci = 0;", decl + "  int exc_bci = 0;");
      return text;
    }

    // ---- one instruction

    String insn(AbstractInsnNode n, Frame<BasicValue> fb, int bci) throws Rejected {
      List<SV> st = stack(fb);
      int D = depth(fb);
      int op = n.getOpcode();
      // top values: t(0) is the top
      java.util.function.IntFunction<SV> t = k -> st.get(st.size() - 1 - k);
      java.util.function.IntFunction<String> tv = k -> slot(t.apply(k).slot, t.apply(k).kind);
      switch (op) {
        case Opcodes.NOP: return ";";
        case Opcodes.ACONST_NULL: return slot(D, 'a') + " = nullptr;";
        case Opcodes.ICONST_M1: case Opcodes.ICONST_0: case Opcodes.ICONST_1: case Opcodes.ICONST_2:
        case Opcodes.ICONST_3: case Opcodes.ICONST_4: case Opcodes.ICONST_5:
          return slot(D, 'i') + " = " + (op - Opcodes.ICONST_0) + ";";
        case Opcodes.LCONST_0: case Opcodes.LCONST_1: return slot(D, 'l') + " = " + (op - Opcodes.LCONST_0) + ";";
        case Opcodes.FCONST_0: case Opcodes.FCONST_1: case Opcodes.FCONST_2: return slot(D, 'f') + " = " + (op - Opcodes.FCONST_0) + ".0f;";
        case Opcodes.DCONST_0: case Opcodes.DCONST_1: return slot(D, 'd') + " = " + (op - Opcodes.DCONST_0) + ".0;";
        case Opcodes.BIPUSH: case Opcodes.SIPUSH: return slot(D, 'i') + " = " + ((IntInsnNode) n).operand + ";";
        case Opcodes.LDC: return ldc((LdcInsnNode) n, fb, bci, D);
        case Opcodes.ILOAD: case Opcodes.LLOAD: case Opcodes.FLOAD: case Opcodes.DLOAD: case Opcodes.ALOAD: {
          char k = "ilfda".charAt(op - Opcodes.ILOAD);
          return slot(D, k) + " = " + local(((VarInsnNode) n).var, k) + ";";
        }
        case Opcodes.ISTORE: case Opcodes.LSTORE: case Opcodes.FSTORE: case Opcodes.DSTORE: case Opcodes.ASTORE: {
          char k = "ilfda".charAt(op - Opcodes.ISTORE);
          return local(((VarInsnNode) n).var, k) + " = " + tv.apply(0) + ";";
        }
        case Opcodes.IALOAD: case Opcodes.LALOAD: case Opcodes.FALOAD: case Opcodes.DALOAD: case Opcodes.AALOAD:
        case Opcodes.BALOAD: case Opcodes.CALOAD: case Opcodes.SALOAD: {
          SV arr = t.apply(1);
          String a = tv.apply(1), i = tv.apply(0);
          String check = arrayCheck(fb, bci, a, i);
          String load = switch (op) {
            case Opcodes.IALOAD -> slot(arr.slot, 'i') + " = *aot_array_addr<jint>(" + a + ", T_INT, " + i + ");";
            case Opcodes.LALOAD -> slot(arr.slot, 'l') + " = *aot_array_addr<jlong>(" + a + ", T_LONG, " + i + ");";
            case Opcodes.FALOAD -> slot(arr.slot, 'f') + " = *aot_array_addr<jfloat>(" + a + ", T_FLOAT, " + i + ");";
            case Opcodes.DALOAD -> slot(arr.slot, 'd') + " = *aot_array_addr<jdouble>(" + a + ", T_DOUBLE, " + i + ");";
            case Opcodes.AALOAD -> slot(arr.slot, 'a') + " = ((objArrayOop) " + a + ")->obj_at(" + i + ");";
            case Opcodes.BALOAD -> slot(arr.slot, 'i') + " = *aot_array_addr<jbyte>(" + a + ", T_BYTE, " + i + ");";
            case Opcodes.CALOAD -> slot(arr.slot, 'i') + " = *aot_array_addr<jchar>(" + a + ", T_CHAR, " + i + ");";
            default -> slot(arr.slot, 'i') + " = *aot_array_addr<jshort>(" + a + ", T_SHORT, " + i + ");";
          };
          return "{ " + check + " " + load + " }";
        }
        case Opcodes.IASTORE: case Opcodes.LASTORE: case Opcodes.FASTORE: case Opcodes.DASTORE: case Opcodes.AASTORE:
        case Opcodes.BASTORE: case Opcodes.CASTORE: case Opcodes.SASTORE: {
          String a = tv.apply(2), i = tv.apply(1), v = tv.apply(0);
          String check = arrayCheck(fb, bci, a, i);
          String store = switch (op) {
            case Opcodes.IASTORE -> "*aot_array_addr<jint>(" + a + ", T_INT, " + i + ") = " + v + ";";
            case Opcodes.LASTORE -> "*aot_array_addr<jlong>(" + a + ", T_LONG, " + i + ") = " + v + ";";
            case Opcodes.FASTORE -> "*aot_array_addr<jfloat>(" + a + ", T_FLOAT, " + i + ") = " + v + ";";
            case Opcodes.DASTORE -> "*aot_array_addr<jdouble>(" + a + ", T_DOUBLE, " + i + ") = " + v + ";";
            case Opcodes.AASTORE -> "if (!aot_store_check(" + a + ", " + v + ")) " + throwing(fb, bci, "aot_throw_ase(f, " + bci + ")")
                + " ((objArrayOop) " + a + ")->obj_at_put(" + i + ", " + v + ");";
            case Opcodes.BASTORE -> "*aot_array_addr<jbyte>(" + a + ", T_BYTE, " + i + ") = (jbyte) aot_bastore_value(" + a + ", " + v + ");";
            case Opcodes.CASTORE -> "*aot_array_addr<jchar>(" + a + ", T_CHAR, " + i + ") = (jchar) " + v + ";";
            default -> "*aot_array_addr<jshort>(" + a + ", T_SHORT, " + i + ") = (jshort) " + v + ";";
          };
          return "{ " + check + " " + store + " }";
        }
        case Opcodes.POP: case Opcodes.POP2: return ";";
        case Opcodes.DUP: case Opcodes.DUP_X1: case Opcodes.DUP_X2: case Opcodes.DUP2: case Opcodes.DUP2_X1:
        case Opcodes.DUP2_X2: case Opcodes.SWAP:
          return shuffle(op, st);
        case Opcodes.IADD: return bin(t, 'i', "BytecodeInterpreter::VMintAdd");
        case Opcodes.LADD: return bin(t, 'l', "BytecodeInterpreter::VMlongAdd");
        case Opcodes.FADD: return bin(t, 'f', "BytecodeInterpreter::VMfloatAdd");
        case Opcodes.DADD: return bin(t, 'd', "BytecodeInterpreter::VMdoubleAdd");
        case Opcodes.ISUB: return bin(t, 'i', "BytecodeInterpreter::VMintSub");
        case Opcodes.LSUB: return bin(t, 'l', "BytecodeInterpreter::VMlongSub");
        case Opcodes.FSUB: return bin(t, 'f', "BytecodeInterpreter::VMfloatSub");
        case Opcodes.DSUB: return bin(t, 'd', "BytecodeInterpreter::VMdoubleSub");
        case Opcodes.IMUL: return bin(t, 'i', "BytecodeInterpreter::VMintMul");
        case Opcodes.LMUL: return bin(t, 'l', "BytecodeInterpreter::VMlongMul");
        case Opcodes.FMUL: return bin(t, 'f', "BytecodeInterpreter::VMfloatMul");
        case Opcodes.DMUL: return bin(t, 'd', "BytecodeInterpreter::VMdoubleMul");
        case Opcodes.IDIV: case Opcodes.IREM: case Opcodes.LDIV: case Opcodes.LREM: {
          boolean isLong = op == Opcodes.LDIV || op == Opcodes.LREM;
          String fn = isLong ? (op == Opcodes.LDIV ? "BytecodeInterpreter::VMlongDiv" : "BytecodeInterpreter::VMlongRem")
                             : (op == Opcodes.IDIV ? "BytecodeInterpreter::VMintDiv" : "BytecodeInterpreter::VMintRem");
          return "{ if (" + tv.apply(0) + " == 0) " + throwing(fb, bci, "aot_throw_div0(f, " + bci + ", " + isLong + ")") + " "
              + bin(t, isLong ? 'l' : 'i', fn) + " }";
        }
        case Opcodes.FDIV: return bin(t, 'f', "BytecodeInterpreter::VMfloatDiv");
        case Opcodes.DDIV: return bin(t, 'd', "BytecodeInterpreter::VMdoubleDiv");
        case Opcodes.FREM: return bin(t, 'f', "BytecodeInterpreter::VMfloatRem");
        case Opcodes.DREM: return bin(t, 'd', "BytecodeInterpreter::VMdoubleRem");
        case Opcodes.INEG: return un(t, 'i', 'i', "BytecodeInterpreter::VMintNeg");
        case Opcodes.LNEG: return un(t, 'l', 'l', "BytecodeInterpreter::VMlongNeg");
        case Opcodes.FNEG: return un(t, 'f', 'f', "BytecodeInterpreter::VMfloatNeg");
        case Opcodes.DNEG: return un(t, 'd', 'd', "BytecodeInterpreter::VMdoubleNeg");
        case Opcodes.ISHL: return bin(t, 'i', "BytecodeInterpreter::VMintShl");
        case Opcodes.ISHR: return bin(t, 'i', "BytecodeInterpreter::VMintShr");
        case Opcodes.IUSHR: return slot(t.apply(1).slot, 'i') + " = (jint) BytecodeInterpreter::VMintUshr(" + tv.apply(1) + ", " + tv.apply(0) + ");";
        case Opcodes.LSHL: case Opcodes.LSHR: case Opcodes.LUSHR: {
          String fn = op == Opcodes.LSHL ? "VMlongShl" : op == Opcodes.LSHR ? "VMlongShr" : "VMlongUshr";
          return slot(t.apply(1).slot, 'l') + " = BytecodeInterpreter::" + fn + "(" + tv.apply(1) + ", " + tv.apply(0) + ");";
        }
        case Opcodes.IAND: return bin(t, 'i', "BytecodeInterpreter::VMintAnd");
        case Opcodes.LAND: return bin(t, 'l', "BytecodeInterpreter::VMlongAnd");
        case Opcodes.IOR: return bin(t, 'i', "BytecodeInterpreter::VMintOr");
        case Opcodes.LOR: return bin(t, 'l', "BytecodeInterpreter::VMlongOr");
        case Opcodes.IXOR: return bin(t, 'i', "BytecodeInterpreter::VMintXor");
        case Opcodes.LXOR: return bin(t, 'l', "BytecodeInterpreter::VMlongXor");
        case Opcodes.IINC: {
          IincInsnNode ii = (IincInsnNode) n;
          String l = local(ii.var, 'i');
          return l + " = BytecodeInterpreter::VMintAdd(" + l + ", " + ii.incr + ");";
        }
        case Opcodes.I2L: return un(t, 'i', 'l', "BytecodeInterpreter::VMint2Long");
        case Opcodes.I2F: return un(t, 'i', 'f', "BytecodeInterpreter::VMint2Float");
        case Opcodes.I2D: return un(t, 'i', 'd', "BytecodeInterpreter::VMint2Double");
        case Opcodes.L2I: return un(t, 'l', 'i', "BytecodeInterpreter::VMlong2Int");
        case Opcodes.L2F: return un(t, 'l', 'f', "BytecodeInterpreter::VMlong2Float");
        case Opcodes.L2D: return un(t, 'l', 'd', "BytecodeInterpreter::VMlong2Double");
        case Opcodes.F2I: return un(t, 'f', 'i', "SharedRuntime::f2i");
        case Opcodes.F2L: return un(t, 'f', 'l', "SharedRuntime::f2l");
        case Opcodes.F2D: return un(t, 'f', 'd', "BytecodeInterpreter::VMfloat2Double");
        case Opcodes.D2I: return un(t, 'd', 'i', "SharedRuntime::d2i");
        case Opcodes.D2L: return un(t, 'd', 'l', "SharedRuntime::d2l");
        case Opcodes.D2F: return un(t, 'd', 'f', "BytecodeInterpreter::VMdouble2Float");
        case Opcodes.I2B: return un(t, 'i', 'i', "(jint) BytecodeInterpreter::VMint2Byte");
        case Opcodes.I2C: return un(t, 'i', 'i', "(jint) BytecodeInterpreter::VMint2Char");
        case Opcodes.I2S: return un(t, 'i', 'i', "(jint) BytecodeInterpreter::VMint2Short");
        case Opcodes.LCMP: return slot(t.apply(1).slot, 'i') + " = BytecodeInterpreter::VMlongCompare(" + tv.apply(1) + ", " + tv.apply(0) + ");";
        case Opcodes.FCMPL: case Opcodes.FCMPG:
          return slot(t.apply(1).slot, 'i') + " = BytecodeInterpreter::VMfloatCompare(" + tv.apply(1) + ", " + tv.apply(0) + ", " + (op == Opcodes.FCMPL ? -1 : 1) + ");";
        case Opcodes.DCMPL: case Opcodes.DCMPG:
          return slot(t.apply(1).slot, 'i') + " = BytecodeInterpreter::VMdoubleCompare(" + tv.apply(1) + ", " + tv.apply(0) + ", " + (op == Opcodes.DCMPL ? -1 : 1) + ");";
        case Opcodes.IFEQ: case Opcodes.IFNE: case Opcodes.IFLT: case Opcodes.IFGE: case Opcodes.IFGT: case Opcodes.IFLE: {
          String c = new String[] { "==", "!=", "<", ">=", ">", "<=" }[op - Opcodes.IFEQ];
          return "if (" + tv.apply(0) + " " + c + " 0) " + jump(bci, ((JumpInsnNode) n).label);
        }
        case Opcodes.IF_ICMPEQ: case Opcodes.IF_ICMPNE: case Opcodes.IF_ICMPLT: case Opcodes.IF_ICMPGE: case Opcodes.IF_ICMPGT: case Opcodes.IF_ICMPLE: {
          String c = new String[] { "==", "!=", "<", ">=", ">", "<=" }[op - Opcodes.IF_ICMPEQ];
          return "if (" + tv.apply(1) + " " + c + " " + tv.apply(0) + ") " + jump(bci, ((JumpInsnNode) n).label);
        }
        case Opcodes.IF_ACMPEQ: case Opcodes.IF_ACMPNE:
          return "if (" + tv.apply(1) + (op == Opcodes.IF_ACMPEQ ? " == " : " != ") + tv.apply(0) + ") " + jump(bci, ((JumpInsnNode) n).label);
        case Opcodes.IFNULL: case Opcodes.IFNONNULL:
          return "if (" + tv.apply(0) + (op == Opcodes.IFNULL ? " == nullptr) " : " != nullptr) ") + jump(bci, ((JumpInsnNode) n).label);
        case Opcodes.GOTO: return jump(bci, ((JumpInsnNode) n).label);
        case Opcodes.TABLESWITCH: {
          TableSwitchInsnNode ts = (TableSwitchInsnNode) n;
          StringBuilder b = new StringBuilder("switch (" + tv.apply(0) + ") {");
          for (int k = 0; k < ts.labels.size(); k++) b.append(" case ").append(ts.min + k).append(": ").append(jump(bci, ts.labels.get(k)));
          b.append(" default: ").append(jump(bci, ts.dflt)).append(" }");
          return b.toString();
        }
        case Opcodes.LOOKUPSWITCH: {
          LookupSwitchInsnNode ls = (LookupSwitchInsnNode) n;
          StringBuilder b = new StringBuilder("switch (" + tv.apply(0) + ") {");
          for (int k = 0; k < ls.labels.size(); k++) b.append(" case ").append(ls.keys.get(k)).append(": ").append(jump(bci, ls.labels.get(k)));
          b.append(" default: ").append(jump(bci, ls.dflt)).append(" }");
          return b.toString();
        }
        case Opcodes.IRETURN: case Opcodes.LRETURN: case Opcodes.FRETURN: case Opcodes.DRETURN: case Opcodes.ARETURN: case Opcodes.RETURN: {
          String poll = "if (aot_poll_armed(thread)) {" + saveAll(fb, false) + " if (!aot_poll_slow(f, " + bci + ", tos0 - " + D + ")) "
              + raise(bci) + restoreRefs(fb) + " }";
          if (op == Opcodes.RETURN) return "{ " + poll + " return aot_return_void(f); }";
          char k = "ilfda".charAt(op - Opcodes.IRETURN);
          String v = tv.apply(0);
          String ret = switch (k) {
            case 'i' -> "aot_return_int(f, " + v + ")";
            case 'l' -> "aot_return_long(f, " + v + ")";
            case 'f' -> "aot_return_int(f, *(jint*) &" + v + ")";
            case 'd' -> "aot_return_long(f, *(jlong*) &" + v + ")";
            default -> "aot_return_oop(f, " + v + ")";
          };
          return "{ " + poll + " return " + ret + "; }";
        }
        case Opcodes.GETSTATIC: case Opcodes.PUTSTATIC: case Opcodes.GETFIELD: case Opcodes.PUTFIELD:
          return field((FieldInsnNode) n, fb, bci, st, D);
        case Opcodes.INVOKEVIRTUAL: case Opcodes.INVOKESPECIAL: case Opcodes.INVOKESTATIC: case Opcodes.INVOKEINTERFACE:
          return invoke((MethodInsnNode) n, fb, bci, st, D);
        case Opcodes.INVOKEDYNAMIC:
          return indy((InvokeDynamicInsnNode) n, fb, bci, st, D);
        case Opcodes.MONITORENTER: {
          String o = tv.apply(0);
          return "{ if (" + o + " == nullptr) " + throwing(fb, bci, "aot_throw_npe(f, " + bci + ")") + saveRefs(fb)
              + " int r = aot_monitorenter(f, " + bci + ", " + o + "); if (r == 2) " + bail(fb, bci) + " if (r == 1) " + raise(bci) + restoreRefs(fb) + " }";
        }
        case Opcodes.MONITOREXIT: {
          String o = tv.apply(0);
          return "{ if (" + o + " == nullptr) " + throwing(fb, bci, "aot_throw_npe(f, " + bci + ")") + saveRefs(fb)
              + " if (!aot_monitorexit(f, " + bci + ", " + o + ")) " + raise(bci) + " }";
        }
        case Opcodes.MULTIANEWARRAY:
          return bail(fb, bci);
        case Opcodes.NEW: {
          int cp = cpIndex(bci);
          String o = slot(D, 'a');
          return "{ " + o + " = aot_new_fast(f, " + cp + "); if (" + o + " == nullptr) {" + saveRefs(fb) + " " + o + " = aot_new_slow(f, " + bci + ", " + cp + "); if ("
              + o + " == nullptr) " + raise(bci) + restoreRefs(fb) + " } }";
        }
        case Opcodes.NEWARRAY: {
          String bt = switch (((IntInsnNode) n).operand) {
            case Opcodes.T_BOOLEAN -> "T_BOOLEAN"; case Opcodes.T_CHAR -> "T_CHAR"; case Opcodes.T_FLOAT -> "T_FLOAT"; case Opcodes.T_DOUBLE -> "T_DOUBLE";
            case Opcodes.T_BYTE -> "T_BYTE"; case Opcodes.T_SHORT -> "T_SHORT"; case Opcodes.T_INT -> "T_INT"; default -> "T_LONG";
          };
          SV top = t.apply(0);
          return "{ jint size = " + tv.apply(0) + ";" + saveRefs(fb) + " oop o = aot_newarray(f, " + bci + ", " + bt + ", size); if (o == nullptr) "
              + raise(bci) + restoreRefs(fb) + " " + slot(top.slot, 'a') + " = o; }";
        }
        case Opcodes.ANEWARRAY: {
          SV top = t.apply(0);
          return "{ jint size = " + tv.apply(0) + ";" + saveRefs(fb) + " oop o = aot_anewarray(f, " + bci + ", " + cpIndex(bci) + ", size); if (o == nullptr) "
              + raise(bci) + restoreRefs(fb) + " " + slot(top.slot, 'a') + " = o; }";
        }
        case Opcodes.ARRAYLENGTH: {
          SV top = t.apply(0);
          return "{ if (" + tv.apply(0) + " == nullptr) " + throwing(fb, bci, "aot_throw_npe(f, " + bci + ")") + " " + slot(top.slot, 'i')
              + " = aot_array_length(" + tv.apply(0) + "); }";
        }
        case Opcodes.ATHROW:
          return "{ if (" + tv.apply(0) + " == nullptr) " + throwing(fb, bci, "aot_throw_npe(f, " + bci + ")") + " " + throwing(fb, bci, "aot_athrow(f, " + tv.apply(0) + ")") + " }";
        case Opcodes.CHECKCAST: case Opcodes.INSTANCEOF: {
          int cp = cpIndex(bci);
          SV top = t.apply(0);
          String o = tv.apply(0);
          String klass = "Klass* k = aot_klass_fast(f, " + cp + "); if (k == nullptr) {" + saveRefs(fb) + " k = aot_klass_slow(f, " + bci + ", " + cp + "); if (k == nullptr) "
              + raise(bci) + restoreRefs(fb) + " }";
          if (op == Opcodes.CHECKCAST) {
            return "if (" + o + " != nullptr) { " + klass + " if (!aot_is_subtype(" + o + ", k)) "
                + throwing(fb, bci, "aot_throw_cce(f, " + bci + ", " + o + "->klass(), k)") + " }";
          }
          return "if (" + o + " == nullptr) " + slot(top.slot, 'i') + " = 0; else { " + klass + " " + slot(top.slot, 'i') + " = aot_is_subtype(" + o + ", k) ? 1 : 0; }";
        }
        default:
          throw new Rejected("opcode " + op);
      }
    }

    int cpIndex(int bci) { return (u1(rc.code, bci + 1) << 8) | u1(rc.code, bci + 2); }

    String bin(java.util.function.IntFunction<SV> t, char k, String fn) {
      SV a = t.apply(1), b = t.apply(0);
      return slot(a.slot, k) + " = " + fn + "(" + slot(a.slot, a.kind) + ", " + slot(b.slot, b.kind) + ");";
    }

    String un(java.util.function.IntFunction<SV> t, char from, char to, String fn) {
      SV a = t.apply(0);
      return slot(a.slot, to) + " = " + fn + "(" + slot(a.slot, from) + ");";
    }

    String arrayCheck(Frame<BasicValue> fb, int bci, String a, String i) {
      return "if (" + a + " == nullptr) " + throwing(fb, bci, "aot_throw_npe(f, " + bci + ")")
          + " if (!aot_index_ok(" + a + ", " + i + ")) " + throwing(fb, bci, "aot_throw_aioobe(f, " + bci + ", " + i + ", aot_array_length(" + a + "))");
    }

    // dup, dup_x*, dup2*, swap: the consumed values (bottom to top) and what is pushed back, by index.
    String shuffle(int op, List<SV> st) {
      int n = st.size();
      java.util.function.IntFunction<Integer> sz = k -> size(st.get(n - 1 - k).kind);  // size of the k-th from top
      int[] out;
      int consumed;
      switch (op) {
        case Opcodes.DUP -> { consumed = 1; out = new int[] { 0, 0 }; }
        case Opcodes.DUP_X1 -> { consumed = 2; out = new int[] { 1, 0, 1 }; }
        case Opcodes.DUP_X2 -> {
          if (sz.apply(1) == 2) { consumed = 2; out = new int[] { 1, 0, 1 }; }
          else { consumed = 3; out = new int[] { 2, 0, 1, 2 }; }
        }
        case Opcodes.DUP2 -> {
          if (sz.apply(0) == 2) { consumed = 1; out = new int[] { 0, 0 }; }
          else { consumed = 2; out = new int[] { 0, 1, 0, 1 }; }
        }
        case Opcodes.DUP2_X1 -> {
          if (sz.apply(0) == 2) { consumed = 2; out = new int[] { 1, 0, 1 }; }
          else { consumed = 3; out = new int[] { 1, 2, 0, 1, 2 }; }
        }
        case Opcodes.DUP2_X2 -> {
          if (sz.apply(0) == 2 && sz.apply(1) == 2) { consumed = 2; out = new int[] { 1, 0, 1 }; }
          else if (sz.apply(0) == 2) { consumed = 3; out = new int[] { 2, 0, 1, 2 }; }
          else if (sz.apply(2) == 2) { consumed = 3; out = new int[] { 1, 2, 0, 1, 2 }; }
          else { consumed = 4; out = new int[] { 2, 3, 0, 1, 2, 3 }; }
        }
        default -> { consumed = 2; out = new int[] { 1, 0 }; }  // swap
      }
      List<SV> in = st.subList(n - consumed, n);
      StringBuilder b = new StringBuilder("{");
      for (int k = 0; k < consumed; k++) b.append(' ').append(ctype(in.get(k).kind)).append(" t").append(k).append(" = ").append(slot(in.get(k).slot, in.get(k).kind)).append(';');
      int s = in.get(0).slot;
      for (int idx : out) {
        char k = in.get(idx).kind;
        b.append(' ').append(slot(s, k)).append(" = t").append(idx).append(';');
        s += size(k);
      }
      return b.append(" }").toString();
    }

    String ldc(LdcInsnNode n, Frame<BasicValue> fb, int bci, int D) {
      Object c = n.cst;
      if (c instanceof Integer i) return slot(D, 'i') + " = " + (i == Integer.MIN_VALUE ? "(jint) 0x80000000u" : i.toString()) + ";";
      if (c instanceof Float x) return slot(D, 'f') + " = aot_float_bits(0x" + Integer.toHexString(Float.floatToRawIntBits(x)) + "u);";
      if (c instanceof Long x) return slot(D, 'l') + " = (jlong) 0x" + Long.toHexString(x) + "ull;";
      if (c instanceof Double x) return slot(D, 'd') + " = aot_double_bits(0x" + Long.toHexString(Double.doubleToRawLongBits(x)) + "ull);";
      if (c instanceof String || (c instanceof Type ty && (ty.getSort() == Type.OBJECT || ty.getSort() == Type.ARRAY))) {
        String o = slot(D, 'a');
        return "{ " + o + " = aot_ldc_fast(f, " + bci + "); if (" + o + " == nullptr) {" + saveRefs(fb) + " " + o + " = aot_ldc_slow(f, " + bci
            + "); if (thread->has_pending_exception()) " + raise(bci) + restoreRefs(fb) + " } }";
      }
      return bail(fb, bci);  // MethodType, MethodHandle, dynamic constants
    }

    String field(FieldInsnNode n, Frame<BasicValue> fb, int bci, List<SV> st, int D) {
      int op = n.getOpcode();
      String code = switch (op) {
        case Opcodes.GETSTATIC -> "Bytecodes::_getstatic"; case Opcodes.PUTSTATIC -> "Bytecodes::_putstatic";
        case Opcodes.GETFIELD -> "Bytecodes::_getfield"; default -> "Bytecodes::_putfield";
      };
      char d = n.desc.charAt(0);
      String acc = switch (d) {
        case 'Z', 'B' -> "byte"; case 'C' -> "char"; case 'S' -> "short"; case 'I' -> "int"; case 'F' -> "float";
        case 'J' -> "long"; case 'D' -> "double"; default -> null;
      };
      char k = kind(Type.getType(n.desc));
      StringBuilder b = new StringBuilder("{ ResolvedFieldEntry* e = aot_field_fast(f, " + bci + ", " + code + "); if (e == nullptr) {" + saveRefs(fb)
          + " e = aot_field_slow(f, " + bci + ", " + code + "); if (e == nullptr) " + raise(bci) + restoreRefs(fb) + " }");
      int n0 = st.size();
      String obj;
      if (op == Opcodes.GETSTATIC || op == Opcodes.PUTSTATIC) {
        obj = "aot_static_base(e)";
      } else {
        int objIndex = op == Opcodes.GETFIELD ? n0 - 1 : n0 - 2;
        obj = slot(st.get(objIndex).slot, 'a');
        b.append(" if (").append(obj).append(" == nullptr) ").append(throwing(fb, bci, "aot_throw_npe(f, " + bci + ")"));
      }
      if (op == Opcodes.GETSTATIC || op == Opcodes.GETFIELD) {
        int s = op == Opcodes.GETSTATIC ? D : st.get(n0 - 1).slot;
        String dst = slot(s, k);
        if (acc == null) b.append(" { oop o = ").append(obj).append("; ").append(dst).append(" = aot_get_oop(o, e); }");
        else b.append(" { oop o = ").append(obj).append("; ").append(dst).append(" = AOT_GET(").append(acc).append(", o, e); }");
      } else {
        SV v = st.get(n0 - 1);
        String val = slot(v.slot, v.kind);
        if (d == 'Z') val = "(jbyte) (" + val + " & 1)";
        else if (d == 'B') val = "(jbyte) " + val;
        else if (d == 'C') val = "(jchar) " + val;
        else if (d == 'S') val = "(jshort) " + val;
        if (acc == null) b.append(" { oop o = ").append(obj).append("; aot_put_oop_field(o, e, ").append(val).append("); }");
        else b.append(" { oop o = ").append(obj).append("; AOT_PUT(").append(acc).append(", o, e, ").append(val).append("); }");
      }
      return b.append(" }").toString();
    }

    // The tail of a call whose callee and appendix come from an adapter (invokehandle, invokedynamic).
    String adapterCall(Frame<BasicValue> fb, int bci, List<SV> st, int D, String desc, int argSlots, String resolve, String appendix) {
      int base = D - argSlots;
      char rk = kind(Type.getReturnType(desc));
      int below = 0;
      while (below < st.size() && st.get(below).slot < base) below++;
      StringBuilder restoreAfter = new StringBuilder();
      loadRefs(fb, below, restoreAfter);
      StringBuilder b = new StringBuilder("{" + saveAll(fb, false) + " " + resolve);
      b.append(" Method* callee = e->method(); intptr_t* top = tos0 - ").append(D).append(";");
      b.append(" if (e->has_appendix()) { aot_store_oop(top, ").append(appendix).append("); top--; }");
      b.append(" if (!aot_invoke(f, callee, ").append(bci).append(", top)) ").append(raise(bci));
      b.append(restoreAfter);
      if (rk != 'v') b.append(' ').append(slot(base, rk)).append(" = aot_load_").append(suffix(rk)).append("(f.istate->stack() + 1);");
      return b.append(" }").toString();
    }

    String handle(MethodInsnNode n, Frame<BasicValue> fb, int bci, List<SV> st, int D) {
      int argSlots = 1;
      for (Type a : Type.getArgumentTypes(n.desc)) argSlots += a.getSize();
      String resolve = "ResolvedMethodEntry* e = aot_method_fast(f, " + bci + ", Bytecodes::_invokehandle); if (e == nullptr) { e = aot_method_slow(f, "
          + bci + ", Bytecodes::_invokehandle); if (e == nullptr) " + raise(bci) + " }";
      return adapterCall(fb, bci, st, D, n.desc, argSlots, resolve, "aot_handle_appendix(f, e)");
    }

    String indy(InvokeDynamicInsnNode n, Frame<BasicValue> fb, int bci, List<SV> st, int D) {
      int argSlots = 0;
      for (Type a : Type.getArgumentTypes(n.desc)) argSlots += a.getSize();
      String resolve = "ResolvedIndyEntry* e = aot_indy_fast(f, " + bci + "); if (e == nullptr) { e = aot_indy_slow(f, " + bci + "); if (e == nullptr) "
          + raise(bci) + " }";
      return adapterCall(fb, bci, st, D, n.desc, argSlots, resolve, "aot_indy_appendix(f, " + bci + ")");
    }

    String invoke(MethodInsnNode n, Frame<BasicValue> fb, int bci, List<SV> st, int D) {
      int op = n.getOpcode();
      if (op == Opcodes.INVOKEVIRTUAL && SIG_POLY.test(n.owner, n.name)) return handle(n, fb, bci, st, D);
      if (op == Opcodes.INVOKESPECIAL && n.owner.equals("java/lang/Object") && n.name.equals("<init>") && !inObjectInit) {
        // Object.<init> only registers a finalizer: call it only for a class that has one
        String r = slot(st.get(st.size() - 1).slot, 'a');
        inObjectInit = true;
        String call = invoke(n, fb, bci, st, D);
        inObjectInit = false;
        return "{ if (" + r + " == nullptr) " + throwing(fb, bci, "aot_throw_npe(f, " + bci + ")") + " if (" + r + "->klass()->has_finalizer()) " + call + " }";
      }
      String code = switch (op) {
        case Opcodes.INVOKEVIRTUAL -> "Bytecodes::_invokevirtual"; case Opcodes.INVOKESPECIAL -> "Bytecodes::_invokespecial";
        case Opcodes.INVOKESTATIC -> "Bytecodes::_invokestatic"; default -> "Bytecodes::_invokeinterface";
      };
      int argSlots = 0;
      for (Type a : Type.getArgumentTypes(n.desc)) argSlots += a.getSize();
      if (op != Opcodes.INVOKESTATIC) argSlots++;
      int base = D - argSlots;  // the receiver's (or first argument's) slot
      Type rt = Type.getReturnType(n.desc);
      char rk = kind(rt);
      // values below the arguments, for re-reading oops after the call
      int below = 0, s = 0;
      while (below < st.size() && st.get(below).slot < base) below++;
      StringBuilder restoreAfter = new StringBuilder();
      loadRefs(fb, below, restoreAfter);
      String fast = op == Opcodes.INVOKEINTERFACE ? null : inlineFast(n, op, code, bci, st, below, rk == 'v' ? null : slot(base, rk), base);
      StringBuilder b = new StringBuilder("{" + saveAll(fb, false));
      if (fast != null) b.insert(0, "{ " + fast + " xs" + bci + ": ");
      b.append(" ResolvedMethodEntry* e = aot_method_fast(f, ").append(bci).append(", ").append(code).append("); if (e == nullptr) { e = aot_method_slow(f, ")
          .append(bci).append(", ").append(code).append("); if (e == nullptr) ").append(raise(bci)).append(" }");
      String rcvr = "aot_load_oop(" + slotAddr(base, 'a') + ")";
      switch (op) {
        case Opcodes.INVOKESTATIC -> b.append(" Method* callee = e->method();");
        case Opcodes.INVOKESPECIAL -> b.append(" if (").append(rcvr).append(" == nullptr) { aot_throw_npe(f, ").append(bci).append("); ").append(raise(bci))
            .append(" } Method* callee = e->method();");
        case Opcodes.INVOKEVIRTUAL -> b.append(" oop rcvr = ").append(rcvr).append("; if (rcvr == nullptr) { aot_throw_npe(f, ").append(bci).append("); ")
            .append(raise(bci)).append(" } Method* callee = aot_virtual_callee(e, rcvr);");
        default -> b.append(" Method* callee = aot_interface_callee(f, ").append(bci).append(", e, ").append(rcvr).append("); if (callee == nullptr) ")
            .append(raise(bci));
      }
      String direct = op == Opcodes.INVOKEINTERFACE || !INLINE ? null : resolveFn(n.owner, n.name + n.desc, op);
      if (direct != null) b.append(" if (!aot_invoke_k(f, callee, ").append(bci).append(", tos0 - ").append(D).append(", ").append(direct).append(")) ").append(raise(bci));
      else b.append(" if (!aot_invoke(f, callee, ").append(bci).append(", tos0 - ").append(D).append(")) ").append(raise(bci));
      b.append(restoreAfter);
      if (rk != 'v') {
        b.append(' ').append(slot(base, rk)).append(" = aot_load_").append(suffix(rk)).append("(f.istate->stack() + 1);");
      }
      b.append(" }");
      if (fast != null) b.append(" xd").append(bci).append(": ; }");
      return b.toString();
    }

    // The inlined fast path of a call, or null: the leaf the call resolves to statically, guarded on the
    // callee's entry being that leaf's compiled code. Jumps to xs<bci> (the real call) or xd<bci> (done).
    String inlineFast(MethodInsnNode n, int op, String code, int bci, List<SV> st, int below, String result, int base) {
      if (!INLINE) return null;
      Leaf lf = resolveLeaf(n.owner, n.name + n.desc, op);
      if (lf == null) return null;
      String tag = "x" + bci + "_", slow = "xs" + bci, done = "xd" + bci;
      Inliner in = new Inliner(lf, tag, slow, done);
      List<String[]> args = new ArrayList<>();
      for (int j = below; j < st.size(); j++) args.add(new String[] { slot(st.get(j).slot, st.get(j).kind), String.valueOf(st.get(j).kind) });
      String body;
      try { body = in.emit(args, result, (char) 0); } catch (AnalyzerException | RuntimeException e) { return null; }
      StringBuilder b = new StringBuilder("{ ResolvedMethodEntry* ").append(tag).append("e = nullptr; Method* ").append(tag).append("m = nullptr; ");
      for (String d : in.decls) b.append(d).append(' ');
      b.append(tag).append("e = aot_method_fast(f, ").append(bci).append(", ").append(code).append("); if (!aot_inline_on || ").append(tag)
          .append("e == nullptr) goto ").append(slow).append("; ");
      String rcvr = op == Opcodes.INVOKESTATIC ? null : slot(st.get(below).slot, 'a');
      switch (op) {
        case Opcodes.INVOKESTATIC -> b.append(tag).append("m = ").append(tag).append("e->method(); ");
        case Opcodes.INVOKESPECIAL -> b.append("if (").append(rcvr).append(" == nullptr) goto ").append(slow).append("; ").append(tag).append("m = ").append(tag).append("e->method(); ");
        default -> b.append("if (").append(rcvr).append(" == nullptr) goto ").append(slow).append("; ").append(tag).append("m = aot_virtual_callee(").append(tag).append("e, ").append(rcvr).append("); ");
      }
      b.append("if (((ZeroEntry*) ").append(tag).append("m->from_interpreted_entry())->entry_point() != (address) ").append(lf.fn())
          .append(") goto ").append(slow).append("; ");
      b.append(body).append("}");
      inlinedSites++;
      return b.toString();
    }
  }

  static boolean INLINE = false;
  // --max-bytes N: leave methods with more bytecode interpreted (their code is large, and V8's tier-up of
  // one huge function holds back the rest under dynamic tiering).
  static int MAX_BYTES = Integer.MAX_VALUE;
  static java.util.function.Function<String, String> SUPER_OF = c -> null;

  // The compiled method a call most likely lands on (as resolveLeaf): its function, or null.
  static String resolveFn(String owner, String nameDesc, int op) {
    for (String c = owner; c != null; c = op == Opcodes.INVOKESTATIC ? null : SUPER_OF.apply(c)) {
      String fn = COMPILED_FN.get(c + "." + nameDesc);
      if (fn != null) return fn;
    }
    return null;
  }

  // The leaf a call resolves to: the named method in the named class or, for a virtual or special call,
  // in its first superclass that has it compiled. A wrong guess only costs a failed guard.
  static Leaf resolveLeaf(String owner, String nameDesc, int op) {
    for (String c = owner; c != null; c = op == Opcodes.INVOKESTATIC ? null : SUPER_OF.apply(c)) {
      Leaf lf = LEAVES.get(c + "." + nameDesc);
      if (lf != null) return lf;
    }
    return null;
  }

  // ------------------------------------------------------------------------------------------
  // Inlining of small leaf callees (AOT.md, step 3). A leaf has no calls (but Object.<init>), no
  // allocation, no loops, no monitors, no throw: it reaches no GC point and no safepoint, so no stack
  // walk can see that its frame is missing. Every way it could fail (an unresolved field, a null, an
  // index, a zero divisor, a finalizer) is a jump to the real call, taken only before the body has
  // written anything: the call then runs the callee from its start, as if it had never been inlined.
  // The guard is the callee's entry: it must be this compiled method, so the bytecode is the one
  // inlined (the registry's hash) and a virtual call that lands on an override takes the real call.

  record Leaf(String owner, MethodNode mn, RawCode rc, String fn) {}
  static final Map<String, Leaf> LEAVES = new HashMap<>();
  static boolean ESCAPE = !"false".equals(System.getProperty("aot.escape"));
  static final Map<String, String> COMPILED_FN = new HashMap<>();  // holder.name+desc -> aot_N (pass 0)
  static final Map<String, String> SUPER = new HashMap<>();   // class -> superclass, for resolution
  static int inlinedSites;

  static final Set<Integer> LEAF_OPS = new HashSet<>();
  static {
    int[] ops = { Opcodes.NOP, Opcodes.ACONST_NULL, Opcodes.ICONST_M1, Opcodes.ICONST_0, Opcodes.ICONST_1, Opcodes.ICONST_2, Opcodes.ICONST_3,
        Opcodes.ICONST_4, Opcodes.ICONST_5, Opcodes.LCONST_0, Opcodes.LCONST_1, Opcodes.FCONST_0, Opcodes.FCONST_1, Opcodes.FCONST_2,
        Opcodes.DCONST_0, Opcodes.DCONST_1, Opcodes.BIPUSH, Opcodes.SIPUSH, Opcodes.LDC, Opcodes.ILOAD, Opcodes.LLOAD, Opcodes.FLOAD,
        Opcodes.DLOAD, Opcodes.ALOAD, Opcodes.ISTORE, Opcodes.LSTORE, Opcodes.FSTORE, Opcodes.DSTORE, Opcodes.ASTORE, Opcodes.IALOAD,
        Opcodes.LALOAD, Opcodes.AALOAD, Opcodes.BALOAD, Opcodes.CALOAD, Opcodes.SALOAD, Opcodes.POP, Opcodes.POP2, Opcodes.DUP,
        Opcodes.IADD, Opcodes.LADD, Opcodes.ISUB, Opcodes.LSUB, Opcodes.IMUL, Opcodes.LMUL, Opcodes.IDIV, Opcodes.LDIV, Opcodes.IREM,
        Opcodes.LREM, Opcodes.INEG, Opcodes.LNEG, Opcodes.ISHL, Opcodes.LSHL, Opcodes.ISHR, Opcodes.LSHR, Opcodes.IUSHR, Opcodes.LUSHR,
        Opcodes.IAND, Opcodes.LAND, Opcodes.IOR, Opcodes.LOR, Opcodes.IXOR, Opcodes.LXOR, Opcodes.IINC, Opcodes.I2L, Opcodes.L2I,
        Opcodes.I2B, Opcodes.I2C, Opcodes.I2S, Opcodes.LCMP, Opcodes.IFEQ, Opcodes.IFNE, Opcodes.IFLT, Opcodes.IFGE, Opcodes.IFGT,
        Opcodes.IFLE, Opcodes.IF_ICMPEQ, Opcodes.IF_ICMPNE, Opcodes.IF_ICMPLT, Opcodes.IF_ICMPGE, Opcodes.IF_ICMPGT, Opcodes.IF_ICMPLE,
        Opcodes.IF_ACMPEQ, Opcodes.IF_ACMPNE, Opcodes.GOTO, Opcodes.IRETURN, Opcodes.LRETURN, Opcodes.FRETURN, Opcodes.DRETURN,
        Opcodes.ARETURN, Opcodes.RETURN, Opcodes.GETSTATIC, Opcodes.PUTSTATIC, Opcodes.GETFIELD, Opcodes.PUTFIELD,
        Opcodes.ARRAYLENGTH, Opcodes.IFNULL, Opcodes.IFNONNULL, Opcodes.INVOKESPECIAL };
    for (int o : ops) LEAF_OPS.add(o);
  }

  static final int LEAF_MAX_BYTES = 35;

  // Whether a compiled method may be inlined; null if it may.
  // Ops a leaf may contain only on a path that throws, before any store: the inlined body jumps to the
  // real call there, which runs the callee from the start (nothing it did is visible) and throws.
  static final Set<Integer> ESCAPE_OPS = Set.of(Opcodes.NEW, Opcodes.ATHROW, Opcodes.INVOKEVIRTUAL, Opcodes.INVOKESTATIC,
      Opcodes.INVOKESPECIAL, Opcodes.INVOKEINTERFACE, Opcodes.INVOKEDYNAMIC, Opcodes.LDC, Opcodes.CHECKCAST, Opcodes.INSTANCEOF,
      Opcodes.ANEWARRAY, Opcodes.NEWARRAY, Opcodes.MULTIANEWARRAY, Opcodes.MONITORENTER, Opcodes.MONITOREXIT);
  static boolean escapes(AbstractInsnNode n, boolean thisStable) {
    int op = n.getOpcode();
    if (!ESCAPE_OPS.contains(op)) return false;
    if (op == Opcodes.LDC) return !(((LdcInsnNode) n).cst instanceof Number);
    if (op == Opcodes.INVOKESPECIAL) {
      MethodInsnNode m = (MethodInsnNode) n;
      return !(m.owner.equals("java/lang/Object") && m.name.equals("<init>") && thisStable);
    }
    return true;
  }
  // Whether straight-line code from instruction i reaches athrow (no jump, return or switch first).
  static boolean throwPath(MethodNode mn, int i) {
    for (int j = i; j < mn.instructions.size(); j++) {
      AbstractInsnNode n = mn.instructions.get(j);
      int op = n.getOpcode();
      if (op == Opcodes.ATHROW) return true;
      if (n instanceof JumpInsnNode || n instanceof TableSwitchInsnNode || n instanceof LookupSwitchInsnNode) return false;
      if (op >= Opcodes.IRETURN && op <= Opcodes.RETURN) return false;
    }
    return false;
  }

  static String leafRefusal(String owner, MethodNode mn, RawCode rc) {
    if (rc.code.length > LEAF_MAX_BYTES) return "size";
    if ((mn.access & (Opcodes.ACC_SYNCHRONIZED | Opcodes.ACC_NATIVE | Opcodes.ACC_ABSTRACT)) != 0) return "flags";
    if (!mn.tryCatchBlocks.isEmpty()) return "handlers";
    boolean stored = false;
    Map<LabelNode, Integer> index = new HashMap<>();
    for (int i = 0; i < mn.instructions.size(); i++) if (mn.instructions.get(i) instanceof LabelNode l) index.put(l, i);
    boolean thisStable = (mn.access & Opcodes.ACC_STATIC) == 0;
    for (AbstractInsnNode n : mn.instructions) if (n.getOpcode() == Opcodes.ASTORE && ((VarInsnNode) n).var == 0) thisStable = false;
    Frame<SourceValue>[] sf;
    try { sf = new Analyzer<>(new SourceInterpreter()).analyze(owner, mn); } catch (AnalyzerException e) { return "analysis"; }
    for (int i = 0; i < mn.instructions.size(); i++) {
      AbstractInsnNode n = mn.instructions.get(i);
      int op = n.getOpcode();
      if (op < 0) continue;
      if (ESCAPE && escapes(n, thisStable)) {
        if (stored) return "throws after a store";
        if (!throwPath(mn, i)) return op == Opcodes.INVOKEVIRTUAL || op == Opcodes.INVOKESTATIC || op == Opcodes.INVOKESPECIAL
            || op == Opcodes.INVOKEINTERFACE ? "call" : "op " + op;
        continue;
      }
      if (!LEAF_OPS.contains(op)) return "op " + op;
      if (n instanceof JumpInsnNode j && index.get(j.label) <= i) return "loop";
      if (op == Opcodes.INVOKESPECIAL) {
        MethodInsnNode m = (MethodInsnNode) n;
        if (!m.owner.equals("java/lang/Object") || !m.name.equals("<init>") || !thisStable) return "call";
      }
      if (op == Opcodes.LDC && !(((LdcInsnNode) n).cst instanceof Number)) return "ldc";
      boolean unsafe = switch (op) {
        case Opcodes.IALOAD, Opcodes.LALOAD, Opcodes.AALOAD, Opcodes.BALOAD, Opcodes.CALOAD, Opcodes.SALOAD, Opcodes.ARRAYLENGTH,
            Opcodes.IDIV, Opcodes.LDIV, Opcodes.IREM, Opcodes.LREM, Opcodes.INVOKESPECIAL, Opcodes.GETFIELD, Opcodes.PUTFIELD,
            Opcodes.GETSTATIC, Opcodes.PUTSTATIC -> true;  // field ones: resolution, checked before the body
        default -> false;
      };
      // fields are resolved before the body runs; a field op is unsafe after a store only for its null check
      if (op == Opcodes.GETSTATIC || op == Opcodes.PUTSTATIC) unsafe = false;
      if (op == Opcodes.GETFIELD || op == Opcodes.PUTFIELD) {
        if (sf[i] == null) continue;
        int d = sf[i].getStackSize();
        unsafe = !onThis(sf, i, op == Opcodes.GETFIELD ? d - 1 : d - 2, thisStable);
      }
      if (unsafe && stored) return "fails after a store";
      if (op == Opcodes.PUTFIELD || op == Opcodes.PUTSTATIC) stored = true;
    }
    return null;
  }

  // Whether stack entry `pos` before instruction i is the unchanged `this`: produced by aload_0 only.
  static boolean onThis(Frame<SourceValue>[] sf, int i, int pos, boolean thisStable) {
    if (!thisStable || sf[i] == null) return false;
    SourceValue v = sf[i].getStack(pos);
    if (v.insns.isEmpty()) return false;
    for (AbstractInsnNode p : v.insns) if (!(p.getOpcode() == Opcodes.ALOAD && ((VarInsnNode) p).var == 0)) return false;
    return true;
  }

  // The C code of one inlined call: a block that either computes the result into `result` and jumps to
  // `done`, or jumps to `slow` having written nothing. `args` are the caller's variables, in local order.
  static final class Inliner {
    final Leaf leaf; final String tag; final String slow, done;
    final Set<String> decls = new LinkedHashSet<>();
    final StringBuilder pre = new StringBuilder(), body = new StringBuilder();
    final boolean thisStable;
    Inliner(Leaf leaf, String tag, String slow, String done) {
      this.leaf = leaf; this.tag = tag; this.slow = slow; this.done = done;
      boolean t = (leaf.mn.access & Opcodes.ACC_STATIC) == 0;
      for (AbstractInsnNode n : leaf.mn.instructions) if (n.getOpcode() == Opcodes.ASTORE && ((VarInsnNode) n).var == 0) t = false;
      thisStable = t;
    }
    String var(String v, char k) { decls.add(MethodCompiler.ctype(k) + " " + v + " = 0;"); return v; }
    String l(int n, char k) { return var(tag + "l" + n + "_" + k, k); }
    String s(int j, char k) { return var(tag + "s" + j + "_" + k, k); }

    String emit(List<String[]> args, String result, char rk) throws AnalyzerException {
      MethodNode mn = leaf.mn;
      Frame<BasicValue>[] frames = new Analyzer<>(new BasicInterpreter()).analyze(leaf.owner, mn);
      sframes = new Analyzer<>(new SourceInterpreter()).analyze(leaf.owner, mn);
      int n = 0;
      for (String[] a : args) { body.append(l(n, a[1].charAt(0))).append(" = ").append(a[0]).append("; "); n += MethodCompiler.size(a[1].charAt(0)); }
      // per-stack-entry "is the unchanged this" flags, by simulation over the (forward-only) code
      int real = 0;
      boolean dead = false;  // after a jump to the slow path, up to the next label
      for (int i = 0; i < mn.instructions.size(); i++) {
        AbstractInsnNode x = mn.instructions.get(i);
        if (x instanceof LabelNode) { body.append(tag).append("I").append(i).append(": ; "); dead = false; }
        int op = x.getOpcode();
        if (op < 0) continue;
        int bci = leaf.rc.bcis[real++];
        Frame<BasicValue> fr = frames[i];
        if (fr == null || dead) continue;  // unreachable
        if (ESCAPE && escapes(x, thisStable)) { body.append("goto ").append(slow).append("; "); dead = true; continue; }
        int d = fr.getStackSize();
        java.util.function.IntFunction<String> top = k -> { BasicValue v = fr.getStack(d - 1 - k); return s(d - 1 - k, MethodCompiler.kind(v)); };
        java.util.function.IntFunction<Character> topK = k -> MethodCompiler.kind(fr.getStack(d - 1 - k));
        String code = switch (op) {
          case Opcodes.NOP -> ";";
          case Opcodes.ACONST_NULL -> s(d, 'a') + " = nullptr;";
          case Opcodes.ICONST_M1, Opcodes.ICONST_0, Opcodes.ICONST_1, Opcodes.ICONST_2, Opcodes.ICONST_3, Opcodes.ICONST_4, Opcodes.ICONST_5 ->
              s(d, 'i') + " = " + (op - Opcodes.ICONST_0) + ";";
          case Opcodes.LCONST_0, Opcodes.LCONST_1 -> s(d, 'l') + " = " + (op - Opcodes.LCONST_0) + ";";
          case Opcodes.FCONST_0, Opcodes.FCONST_1, Opcodes.FCONST_2 -> s(d, 'f') + " = " + (op - Opcodes.FCONST_0) + ".0f;";
          case Opcodes.DCONST_0, Opcodes.DCONST_1 -> s(d, 'd') + " = " + (op - Opcodes.DCONST_0) + ".0;";
          case Opcodes.BIPUSH, Opcodes.SIPUSH -> s(d, 'i') + " = " + ((IntInsnNode) x).operand + ";";
          case Opcodes.LDC -> {
            Object c = ((LdcInsnNode) x).cst;
            if (c instanceof Integer v) yield s(d, 'i') + " = (jint) " + v + ";";
            if (c instanceof Long v) yield s(d, 'l') + " = (jlong) " + v + "LL;";
            if (c instanceof Float v) yield s(d, 'f') + " = aot_float_bits(0x" + Integer.toHexString(Float.floatToRawIntBits(v)) + "u);";
            yield s(d, 'd') + " = aot_double_bits(0x" + Long.toHexString(Double.doubleToRawLongBits((Double) c)) + "ull);";
          }
          case Opcodes.ILOAD, Opcodes.LLOAD, Opcodes.FLOAD, Opcodes.DLOAD, Opcodes.ALOAD -> {
            char k = "ilfda".charAt(op - Opcodes.ILOAD);
            yield s(d, k) + " = " + l(((VarInsnNode) x).var, k) + ";";
          }
          case Opcodes.ISTORE, Opcodes.LSTORE, Opcodes.FSTORE, Opcodes.DSTORE, Opcodes.ASTORE -> {
            char k = "ilfda".charAt(op - Opcodes.ISTORE);
            yield l(((VarInsnNode) x).var, k) + " = " + top.apply(0) + ";";
          }
          case Opcodes.IINC -> { IincInsnNode ii = (IincInsnNode) x; yield l(ii.var, 'i') + " = BytecodeInterpreter::VMintAdd(" + l(ii.var, 'i') + ", " + ii.incr + ");"; }
          case Opcodes.POP -> ";";
          case Opcodes.POP2 -> ";";
          case Opcodes.DUP -> s(d, topK.apply(0)) + " = " + top.apply(0) + ";";
          case Opcodes.IADD -> bin(d, 'i', top, "VMintAdd"); case Opcodes.LADD -> bin(d, 'l', top, "VMlongAdd");
          case Opcodes.ISUB -> bin(d, 'i', top, "VMintSub"); case Opcodes.LSUB -> bin(d, 'l', top, "VMlongSub");
          case Opcodes.IMUL -> bin(d, 'i', top, "VMintMul"); case Opcodes.LMUL -> bin(d, 'l', top, "VMlongMul");
          case Opcodes.IAND -> bin(d, 'i', top, "VMintAnd"); case Opcodes.LAND -> bin(d, 'l', top, "VMlongAnd");
          case Opcodes.IOR -> bin(d, 'i', top, "VMintOr"); case Opcodes.LOR -> bin(d, 'l', top, "VMlongOr");
          case Opcodes.IXOR -> bin(d, 'i', top, "VMintXor"); case Opcodes.LXOR -> bin(d, 'l', top, "VMlongXor");
          case Opcodes.ISHL -> bin(d, 'i', top, "VMintShl"); case Opcodes.ISHR -> bin(d, 'i', top, "VMintShr");
          case Opcodes.IUSHR -> bin(d, 'i', top, "VMintUshr");
          case Opcodes.LSHL -> bin(d, 'l', top, "VMlongShl"); case Opcodes.LSHR -> bin(d, 'l', top, "VMlongShr");
          case Opcodes.LUSHR -> bin(d, 'l', top, "VMlongUshr");
          case Opcodes.IDIV, Opcodes.IREM -> "if (" + top.apply(0) + " == 0) goto " + slow + "; " + bin(d, 'i', top, op == Opcodes.IDIV ? "VMintDiv" : "VMintRem");
          case Opcodes.LDIV, Opcodes.LREM -> "if (" + top.apply(0) + " == 0) goto " + slow + "; " + bin(d, 'l', top, op == Opcodes.LDIV ? "VMlongDiv" : "VMlongRem");
          case Opcodes.INEG -> s(d - 1, 'i') + " = BytecodeInterpreter::VMintNeg(" + top.apply(0) + ");";
          case Opcodes.LNEG -> s(d - 1, 'l') + " = BytecodeInterpreter::VMlongNeg(" + top.apply(0) + ");";
          case Opcodes.I2L -> s(d - 1, 'l') + " = BytecodeInterpreter::VMint2Long(" + top.apply(0) + ");";
          case Opcodes.L2I -> s(d - 1, 'i') + " = BytecodeInterpreter::VMlong2Int(" + top.apply(0) + ");";
          case Opcodes.I2B -> s(d - 1, 'i') + " = (jint) BytecodeInterpreter::VMint2Byte(" + top.apply(0) + ");";
          case Opcodes.I2C -> s(d - 1, 'i') + " = (jint) BytecodeInterpreter::VMint2Char(" + top.apply(0) + ");";
          case Opcodes.I2S -> s(d - 1, 'i') + " = (jint) BytecodeInterpreter::VMint2Short(" + top.apply(0) + ");";
          case Opcodes.LCMP -> s(d - 2, 'i') + " = BytecodeInterpreter::VMlongCompare(" + top.apply(1) + ", " + top.apply(0) + ");";
          case Opcodes.IFEQ, Opcodes.IFNE, Opcodes.IFLT, Opcodes.IFGE, Opcodes.IFGT, Opcodes.IFLE ->
              "if (" + top.apply(0) + " " + new String[] { "==", "!=", "<", ">=", ">", "<=" }[op - Opcodes.IFEQ] + " 0) goto " + label(x) + ";";
          case Opcodes.IF_ICMPEQ, Opcodes.IF_ICMPNE, Opcodes.IF_ICMPLT, Opcodes.IF_ICMPGE, Opcodes.IF_ICMPGT, Opcodes.IF_ICMPLE ->
              "if (" + top.apply(1) + " " + new String[] { "==", "!=", "<", ">=", ">", "<=" }[op - Opcodes.IF_ICMPEQ] + " " + top.apply(0) + ") goto " + label(x) + ";";
          case Opcodes.IF_ACMPEQ, Opcodes.IF_ACMPNE -> "if (" + top.apply(1) + (op == Opcodes.IF_ACMPEQ ? " == " : " != ") + top.apply(0) + ") goto " + label(x) + ";";
          case Opcodes.IFNULL, Opcodes.IFNONNULL -> "if (" + top.apply(0) + (op == Opcodes.IFNULL ? " == " : " != ") + "nullptr) goto " + label(x) + ";";
          case Opcodes.GOTO -> "goto " + label(x) + ";";
          case Opcodes.IRETURN, Opcodes.LRETURN, Opcodes.FRETURN, Opcodes.DRETURN, Opcodes.ARETURN ->
              (result == null ? "" : result + " = " + top.apply(0) + "; ") + "goto " + done + ";";
          case Opcodes.RETURN -> "goto " + done + ";";
          case Opcodes.ARRAYLENGTH -> "if (" + top.apply(0) + " == nullptr) goto " + slow + "; " + s(d - 1, 'i') + " = aot_array_length(" + top.apply(0) + ");";
          case Opcodes.IALOAD, Opcodes.LALOAD, Opcodes.AALOAD, Opcodes.BALOAD, Opcodes.CALOAD, Opcodes.SALOAD -> {
            String a = top.apply(1), ix = top.apply(0);
            String chk = "if (" + a + " == nullptr || !aot_index_ok(" + a + ", " + ix + ")) goto " + slow + "; ";
            yield chk + switch (op) {
              case Opcodes.IALOAD -> s(d - 2, 'i') + " = *aot_array_addr<jint>(" + a + ", T_INT, " + ix + ");";
              case Opcodes.LALOAD -> s(d - 2, 'l') + " = *aot_array_addr<jlong>(" + a + ", T_LONG, " + ix + ");";
              case Opcodes.AALOAD -> s(d - 2, 'a') + " = ((objArrayOop) " + a + ")->obj_at(" + ix + ");";
              case Opcodes.BALOAD -> s(d - 2, 'i') + " = *aot_array_addr<jbyte>(" + a + ", T_BYTE, " + ix + ");";
              case Opcodes.CALOAD -> s(d - 2, 'i') + " = *aot_array_addr<jchar>(" + a + ", T_CHAR, " + ix + ");";
              default -> s(d - 2, 'i') + " = *aot_array_addr<jshort>(" + a + ", T_SHORT, " + ix + ");";
            };
          }
          case Opcodes.INVOKESPECIAL ->  // Object.<init> on the unchanged this: a no-op unless there is a finalizer
              "if (" + top.apply(0) + "->klass()->has_finalizer()) goto " + slow + ";";
          case Opcodes.GETFIELD, Opcodes.PUTFIELD, Opcodes.GETSTATIC, Opcodes.PUTSTATIC -> field((FieldInsnNode) x, i, bci, d, top, fr);
          default -> throw new IllegalStateException("leaf op " + op);
        };
        body.append(code).append(' ');
      }
      return pre.toString() + body;  // the declarations (decls) go first, written by the caller
    }

    String label(AbstractInsnNode x) { return tag + "I" + leaf.mn.instructions.indexOf(((JumpInsnNode) x).label); }

    String bin(int d, char k, java.util.function.IntFunction<String> top, String fn) {
      return s(d - 2, k) + " = BytecodeInterpreter::" + fn + "(" + top.apply(1) + ", " + top.apply(0) + ");";
    }

    // The field's entry is looked up in the callee's constant pool cache before the body; unresolved -> slow.
    String field(FieldInsnNode n, int i, int bci, int d, java.util.function.IntFunction<String> top, Frame<BasicValue> fr) {
      int op = n.getOpcode();
      String code = switch (op) {
        case Opcodes.GETSTATIC -> "Bytecodes::_getstatic"; case Opcodes.PUTSTATIC -> "Bytecodes::_putstatic";
        case Opcodes.GETFIELD -> "Bytecodes::_getfield"; default -> "Bytecodes::_putfield";
      };
      String fe = tag + "f" + i;
      decls.add("ResolvedFieldEntry* " + fe + " = nullptr;");
      pre.append(fe).append(" = aot_callee_field(").append(tag).append("m, ").append(bci).append(", ").append(code).append("); if (")
          .append(fe).append(" == nullptr) goto ").append(slow).append("; ");
      char dsc = n.desc.charAt(0);
      String acc = switch (dsc) {
        case 'Z', 'B' -> "byte"; case 'C' -> "char"; case 'S' -> "short"; case 'I' -> "int"; case 'F' -> "float";
        case 'J' -> "long"; case 'D' -> "double"; default -> null;
      };
      char k = MethodCompiler.kind(Type.getType(n.desc));
      String obj;
      StringBuilder b = new StringBuilder();
      if (op == Opcodes.GETSTATIC || op == Opcodes.PUTSTATIC) obj = "aot_static_base(" + fe + ")";
      else {
        obj = op == Opcodes.GETFIELD ? top.apply(0) : top.apply(1);
        // the receiver of the call is non-null; any other object is checked (the slow path throws)
        int objPos = op == Opcodes.GETFIELD ? d - 1 : d - 2;
        if (!onThis(sframes, i, objPos, thisStable)) b.append("if (").append(obj).append(" == nullptr) goto ").append(slow).append("; ");
      }
      if (op == Opcodes.GETSTATIC || op == Opcodes.GETFIELD) {
        String dst = s(op == Opcodes.GETSTATIC ? d : d - 1, k);
        if (acc == null) b.append("{ oop o = ").append(obj).append("; ").append(dst).append(" = aot_get_oop(o, ").append(fe).append("); }");
        else b.append("{ oop o = ").append(obj).append("; ").append(dst).append(" = AOT_GET(").append(acc).append(", o, ").append(fe).append("); }");
      } else {
        String val = top.apply(0);
        if (dsc == 'Z') val = "(jbyte) (" + val + " & 1)";
        else if (dsc == 'B') val = "(jbyte) " + val;
        else if (dsc == 'C') val = "(jchar) " + val;
        else if (dsc == 'S') val = "(jshort) " + val;
        if (acc == null) b.append("{ oop o = ").append(obj).append("; aot_put_oop_field(o, ").append(fe).append(", ").append(val).append("); }");
        else b.append("{ oop o = ").append(obj).append("; AOT_PUT(").append(acc).append(", o, ").append(fe).append(", ").append(val).append("); }");
      }
      return b.toString();
    }

    Frame<SourceValue>[] sframes;
  }

  // ------------------------------------------------------------------------------------------

  static String cString(String s) {
    StringBuilder b = new StringBuilder("\"");
    for (byte x : s.getBytes(java.nio.charset.StandardCharsets.UTF_8)) {
      int c = x & 0xff;
      if (c >= 0x20 && c < 0x7f && c != '"' && c != '\\' && c != '?') b.append((char) c);
      else b.append(String.format("\\%03o", c));
    }
    return b.append('"').toString();
  }

  record Want(String holder, String name, String desc) {}

  // Hidden-class methods wanted, by content: "holder.name(desc)#hash" (holder without its +0x suffix).
  static final Set<String> HIDDEN = new HashSet<>();
  // With dumping on, LambdaForm methods get debug names (invoke070_LLI_L for invoke): a dumped method
  // is matched by holder, descriptor and bytecode hash, and compiled under the name the profile saw.
  static final Map<String, Set<String>> HIDDEN_NAMES = new HashMap<>();
  static String hiddenShape(String holder, String nameDesc, String hash) {
    return holder + "|" + nameDesc.substring(nameDesc.indexOf('(')) + "#" + hash;
  }

  static List<Want> readList(String file) throws IOException {
    List<Want> l = new ArrayList<>();
    for (String line : Files.readAllLines(Path.of(file))) {
      line = line.trim();
      if (line.isEmpty() || line.startsWith("#")) continue;
      String[] parts = line.split(" ");
      String m = null;
      for (String p : parts) if (p.contains("(") || p.endsWith(".*")) { m = p; break; }
      if (m == null) continue;
      if (m.endsWith(".*")) { l.add(new Want(m.substring(0, m.length() - 2), null, null)); continue; }
      int hash = m.indexOf('#');
      if (hash >= 0) {
        String h = m.substring(hash + 1);
        String hk = m.substring(0, hash) + "#" + (h.contains("/") ? h.substring(0, h.indexOf('/')) : h);
        HIDDEN.add(hk);
        String nd = m.substring(0, hash), holder = nd.substring(0, nd.lastIndexOf('.', nd.indexOf('(')));
        String nameDesc = nd.substring(holder.length() + 1);
        HIDDEN_NAMES.computeIfAbsent(hiddenShape(holder, nameDesc, hk.substring(hk.indexOf('#') + 1)), k -> new TreeSet<>())
            .add(nameDesc.substring(0, nameDesc.indexOf('(')));
        continue;
      }
      int paren = m.indexOf('(');
      int dot = m.lastIndexOf('.', paren);
      l.add(new Want(m.substring(0, dot), m.substring(dot + 1, paren), m.substring(paren)));
    }
    return l;
  }

  static byte[] capVersion(byte[] b) {
    int major = ((b[6] & 0xff) << 8) | (b[7] & 0xff);
    if (major <= 65) return b;
    byte[] c = b.clone();
    c[6] = 0; c[7] = 65;
    return c;
  }

  public static void main(String[] args) throws Exception {
    String jdk = null, cp = "", list = null, outDir = null, classesDir = null;
    int perFile = 150, limit = Integer.MAX_VALUE;
    for (int i = 0; i < args.length; i++) {
      switch (args[i]) {
        case "--jdk" -> jdk = args[++i];
        case "--cp" -> cp = args[++i];
        case "--methods" -> list = args[++i];
        case "--out" -> outDir = args[++i];
        case "--per-file" -> perFile = Integer.parseInt(args[++i]);
        case "--limit" -> limit = Integer.parseInt(args[++i]);
        case "--max-bytes" -> MAX_BYTES = Integer.parseInt(args[++i]);
        case "--classes-dir" -> classesDir = args[++i];
        default -> throw new IllegalArgumentException(args[i]);
      }
    }
    Classes classes = new Classes(jdk, cp);
    Map<String, ClassNode> polyOwners = new HashMap<>();
    SIG_POLY = (o, name) -> {
      if (!o.equals("java/lang/invoke/MethodHandle") && !o.equals("java/lang/invoke/VarHandle")) return false;
      ClassNode c = polyOwners.computeIfAbsent(o, k -> {
        try {
          ClassNode x = new ClassNode();
          new ClassReader(capVersion(classes.read(k))).accept(x, ClassReader.SKIP_CODE);
          return x;
        } catch (IOException e) { throw new UncheckedIOException(e); }
      });
      for (MethodNode m : c.methods) {
        if (m.name.equals(name) && (m.access & Opcodes.ACC_NATIVE) != 0 && (m.access & Opcodes.ACC_VARARGS) != 0) return true;
      }
      return false;
    };
    Map<String, ClassNode> nodes = new HashMap<>();
    Map<String, Map<String, RawCode>> raws = new HashMap<>();
    List<String> functions = new ArrayList<>(), table = new ArrayList<>();
    Map<String, Integer> rejected = new TreeMap<>();
    int missing = 0, bailSites = 0, bailMethods = 0;
    Set<String> seen = new HashSet<>();
    PrintWriter report = new PrintWriter(new FileWriter(new File(outDir, "aotgen_report.txt")));
    Map<String, Set<String>> dumped = new HashMap<>();
    Set<String> foundHidden = new HashSet<>();
    List<Want> wants = list != null ? readList(list) : new ArrayList<>();
    if (classesDir != null) {
      // class files dumped by the JDK (hidden classes): compiled whole, known by the name in the file
      for (String dir : classesDir.split(":"))
      try (var files = Files.walk(Path.of(dir))) {
        for (Path f : (Iterable<Path>) files.filter(x -> x.toString().endsWith(".class")).sorted()::iterator) {
          byte[] bytes = Files.readAllBytes(f);
          ClassNode cn = new ClassNode();
          new ClassReader(capVersion(bytes)).accept(cn, ClassReader.SKIP_FRAMES | ClassReader.SKIP_DEBUG);
          // with dumping on, the JDK numbers LambdaForm classes (LambdaForm$MH999); without, it does not
          cn.name = cn.name.replaceFirst("^(java/lang/invoke/LambdaForm\\$[A-Za-z]+)\\d+$", "$1");
          String key = cn.name + "#" + f.getFileName();
          nodes.put(key, cn);
          raws.put(key, rawCode(bytes));
          wants.add(new Want(key, null, null));
        }
      }
    }
    Map<String, String> superOf = new HashMap<>();
    SUPER_OF = c -> superOf.computeIfAbsent(c, k -> {
      try {
        byte[] by = classes.read(k);
        if (by == null) return "";
        String sup = new ClassReader(capVersion(by)).getSuperName();
        return sup == null ? "" : sup;
      } catch (IOException e) { return ""; }
    }).isEmpty() ? null : superOf.get(c);
    boolean inlineWanted = !"false".equals(System.getProperty("aot.inline"));
    if (inlineWanted && !"false".equals(System.getProperty("aot.leafclosure"))) {
      // Leaf callees of the listed methods are compiled too (appended after the list, so -Daot.max
      // prefixes keep the list first): a call is inlined only where the callee's entry is its own
      // compiled function.
      java.util.function.Function<String, ClassNode> load = h -> {
        if (!nodes.containsKey(h)) {
          ClassNode c = null;
          try {
            byte[] by = classes.read(h);
            if (by != null) {
              c = new ClassNode();
              new ClassReader(capVersion(by)).accept(c, ClassReader.SKIP_FRAMES | ClassReader.SKIP_DEBUG);
              raws.put(h, rawCode(by));
            }
          } catch (IOException e) { c = null; }
          nodes.put(h, c);
        }
        return nodes.get(h);
      };
      Set<String> have = new HashSet<>();
      for (Want w : wants) if (w.name != null) have.add(w.holder + "." + w.name + w.desc);
      List<Want> extra = new ArrayList<>();
      for (Want w : new ArrayList<>(wants)) {
        if (w.holder.contains("#")) continue;
        ClassNode cn = load.apply(w.holder);
        if (cn == null) continue;
        for (MethodNode mn : cn.methods) {
          if (w.name != null && !(mn.name.equals(w.name) && mn.desc.equals(w.desc))) continue;
          for (AbstractInsnNode x : mn.instructions) {
            if (!(x instanceof MethodInsnNode m) || x.getOpcode() == Opcodes.INVOKEINTERFACE) continue;
            for (String c = m.owner; c != null && !c.startsWith("["); c = x.getOpcode() == Opcodes.INVOKESTATIC ? null : SUPER_OF.apply(c)) {
              ClassNode cc = load.apply(c);
              if (cc == null) break;
              MethodNode target = null;
              for (MethodNode t : cc.methods) if (t.name.equals(m.name) && t.desc.equals(m.desc)) target = t;
              if (target == null) continue;
              String key = c + "." + m.name + m.desc;
              if (have.add(key)) {
                RawCode rc = raws.get(c).get(m.name + m.desc);
                if (rc != null && leafRefusal(c, target, rc) == null) extra.add(new Want(c, m.name, m.desc));
              }
              break;
            }
          }
        }
      }
      wants.addAll(extra);
      System.out.println("leaf closure: " + extra.size() + " leaf callees added");
    }
    PrintWriter finalReport = report;
    Map<String, Integer> leafRefusals = new TreeMap<>();
    for (int pass = inlineWanted ? 0 : 1; pass < 2; pass++) {
    INLINE = pass == 1 && inlineWanted;
    functions.clear(); table.clear(); rejected.clear(); seen.clear(); foundHidden.clear();
    missing = 0; bailSites = 0; bailMethods = 0; inlinedSites = 0;
    report = pass == 0 ? new PrintWriter(Writer.nullWriter()) : finalReport;
    for (Want w : wants) {
      if (functions.size() >= limit) break;
      ClassNode cn = nodes.get(w.holder);
      if (cn == null && !nodes.containsKey(w.holder)) {
        byte[] bytes = classes.read(w.holder);
        if (bytes != null) {
          cn = new ClassNode();
          new ClassReader(capVersion(bytes)).accept(cn, ClassReader.SKIP_FRAMES | ClassReader.SKIP_DEBUG);
          raws.put(w.holder, rawCode(bytes));
        }
        nodes.put(w.holder, cn);
      }
      if (cn == null) { missing++; report.println("missing class " + w.holder); continue; }
      boolean found = w.name == null;
      List<MethodNode> todo = new ArrayList<>();
      for (MethodNode mn : cn.methods) {
        RawCode r = raws.get(w.holder).get(mn.name + mn.desc);
        // A dumped class is compiled whole only without a list; with one, only the hidden methods it
        // names (none named: none compiled — it used to compile every dumped class whole then).
        if (w.holder.contains("#") && list != null) {
          if (r == null) continue;
          String h = String.format("%08x", bytecodeHash(r));
          for (String nm : HIDDEN_NAMES.getOrDefault(hiddenShape(cn.name, mn.name + mn.desc, h), Set.of())) {
            MethodNode copy = new MethodNode(mn.access, nm, mn.desc, mn.signature, null);
            mn.accept(copy);
            copy.name = nm;
            raws.get(w.holder).putIfAbsent(nm + mn.desc, r);
            foundHidden.add(cn.name + "." + nm + mn.desc + "#" + h);
            todo.add(copy);
          }
        } else todo.add(mn);
      }
      for (MethodNode mn : todo) {
        if (w.name != null && !(mn.name.equals(w.name) && mn.desc.equals(w.desc))) continue;
        found = true;
        RawCode rc0 = raws.get(w.holder).get(mn.name + mn.desc);
        String key = cn.name + "." + mn.name + mn.desc + (w.holder.contains("#") && rc0 != null ? "#" + Integer.toHexString(bytecodeHash(rc0)) + "/" + rc0.code.length : "");
        if (!seen.add(key)) continue;
        RawCode rc = raws.get(w.holder).get(mn.name + mn.desc);
        if (rc == null) { if (w.name != null) report.println("no code " + key); continue; }
        String fn = "aot_" + functions.size();
        try {
          MethodCompiler mc = new MethodCompiler(cn.name, mn, rc, fn);
          functions.add(mc.compile());
          if (pass == 0 && !w.holder.contains("#")) COMPILED_FN.put(cn.name + "." + mn.name + mn.desc, fn);
          if (pass == 0 && !w.holder.contains("#")) {
            String why = leafRefusal(cn.name, mn, rc);
            if (why == null) LEAVES.put(cn.name + "." + mn.name + mn.desc, new Leaf(cn.name, mn, rc, fn));
            else leafRefusals.merge(why.startsWith("op ") ? "op" : why, 1, Integer::sum);
          }
          table.add("  { " + cString(cn.name) + ", " + cString(mn.name) + ", " + cString(mn.desc) + ", " + fn + ", " + rc.code.length + ", "
              + rc.maxLocals + ", " + rc.maxStack + ", 0x" + Integer.toHexString(bytecodeHash(rc)) + "u },");
          if (mc.bails > 0) { bailSites += mc.bails; bailMethods++; report.println("bails " + mc.bails + " " + key); }
        } catch (Rejected | AnalyzerException e) {
          rejected.merge(e.getMessage().replaceAll("\\d+", "N"), 1, Integer::sum);
          report.println("rejected " + key + ": " + e.getMessage());
        }
      }
      if (!found) { missing++; report.println("missing method " + w.holder + "." + w.name + w.desc); }
    }
    }
    // files
    String head = "// Generated by spikes/wasm-jvm/aot/compiler (AOT.md). Do not edit.\n#include \"aot_zero.hpp\"\n"
        + "#pragma clang diagnostic ignored \"-Wunused-label\"\n#pragma clang diagnostic ignored \"-Wunused-variable\"\n"
        + "#pragma clang diagnostic ignored \"-Wunused-but-set-variable\"\n#pragma clang diagnostic ignored \"-Wunused-value\"\n\n";
    int files = 0;
    for (int i = 0; i < functions.size(); i += perFile, files++) {
      try (PrintWriter w = new PrintWriter(new FileWriter(new File(outDir, "aotgen_" + files + ".cpp")))) {
        w.print(head);
        Set<String> refs = new TreeSet<>();
        for (int j = i; j < Math.min(i + perFile, functions.size()); j++) {
          var mt = java.util.regex.Pattern.compile("(?:\\(address\\) |, )(aot_\\d+)\\)").matcher(functions.get(j));
          while (mt.find()) refs.add(mt.group(1));
        }
        for (String r : refs) w.println("int " + r + "(Method*, intptr_t, JavaThread*);");
        w.println();
        for (int j = i; j < Math.min(i + perFile, functions.size()); j++) {
          w.print(functions.get(j).replaceFirst("static int ", "int "));
          w.println();
        }
      }
    }
    try (PrintWriter w = new PrintWriter(new FileWriter(new File(outDir, "aotgen_table.cpp")))) {
      w.print("// Generated by spikes/wasm-jvm/aot/compiler (AOT.md). Do not edit.\n#include \"aot_zero.hpp\"\n\n");
      for (int i = 0; i < functions.size(); i++) w.println("int aot_" + i + "(Method*, intptr_t, JavaThread*);");
      w.println("\nextern \"C\" const AotMethod aot_generated_methods[] = {");
      for (String t : table) w.println(t);
      if (table.isEmpty()) w.println("  { \"\", \"\", \"\", nullptr, 0, 0, 0, 0 },");
      w.println("};\nextern \"C\" const int aot_generated_count = " + table.size() + ";");
    }
    for (String h : new TreeSet<>(HIDDEN)) {
      if (foundHidden.contains(h)) continue;
      String nm = h.substring(0, h.indexOf('#'));
      report.println("hidden not found " + h);
    }
    report.close();
    System.out.println("hidden methods wanted " + HIDDEN.size() + ", found in the dumps " + foundHidden.size());
    System.out.println("compiled " + functions.size() + " methods into " + files + " files; " + bailMethods + " methods with " + bailSites
        + " bail-out sites; missing classes " + missing);
    rejected.forEach((k, v) -> System.out.println("  rejected " + v + ": " + k));
    System.out.println("leaves " + LEAVES.size() + ", inlined call sites " + inlinedSites + "; not leaves: " + leafRefusals);
  }
}
