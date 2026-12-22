// See bytecode_jit.hpp.
#include "bytecode_jit.hpp"
#include <algorithm>
#include <cstring>
#include <map>
#include <set>

namespace wjit {
namespace {

// JVMS 6.5.
enum : uint8_t {
  NOP = 0, ACONST_NULL = 1, ICONST_M1 = 2, ICONST_5 = 8, LCONST_0 = 9, LCONST_1 = 10, FCONST_0 = 11, FCONST_2 = 13,
  DCONST_0 = 14, DCONST_1 = 15, BIPUSH = 16, SIPUSH = 17, LDC = 18, LDC_W = 19, LDC2_W = 20,
  ILOAD = 21, LLOAD = 22, FLOAD = 23, DLOAD = 24, ALOAD = 25, ILOAD_0 = 26, ALOAD_3 = 45,
  IALOAD = 46, LALOAD = 47, FALOAD = 48, DALOAD = 49, AALOAD = 50, BALOAD = 51, CALOAD = 52, SALOAD = 53,
  ISTORE = 54, LSTORE = 55, FSTORE = 56, DSTORE = 57, ASTORE = 58, ISTORE_0 = 59, ASTORE_3 = 78,
  IASTORE = 79, LASTORE = 80, FASTORE = 81, DASTORE = 82, AASTORE = 83, BASTORE = 84, CASTORE = 85, SASTORE = 86,
  POP = 87, POP2 = 88, DUP = 89, DUP_X1 = 90, DUP_X2 = 91, DUP2 = 92, DUP2_X1 = 93, DUP2_X2 = 94, SWAP = 95,
  IADD = 96, LADD = 97, FADD = 98, DADD = 99, ISUB = 100, LSUB = 101, FSUB = 102, DSUB = 103,
  IMUL = 104, LMUL = 105, FMUL = 106, DMUL = 107, IDIV = 108, LDIV = 109, FDIV = 110, DDIV = 111,
  IREM = 112, LREM = 113, FREM = 114, DREM = 115, INEG = 116, LNEG = 117, FNEG = 118, DNEG = 119,
  ISHL = 120, LSHL = 121, ISHR = 122, LSHR = 123, IUSHR = 124, LUSHR = 125, IAND = 126, LAND = 127, IOR = 128,
  LOR = 129, IXOR = 130, LXOR = 131, IINC = 132,
  I2L = 133, I2F = 134, I2D = 135, L2I = 136, L2F = 137, L2D = 138, F2I = 139, F2L = 140, F2D = 141,
  D2I = 142, D2L = 143, D2F = 144, I2B = 145, I2C = 146, I2S = 147,
  LCMP = 148, FCMPL = 149, FCMPG = 150, DCMPL = 151, DCMPG = 152, IFEQ = 153, IFLE = 158, IF_ICMPEQ = 159,
  IF_ICMPLE = 164, IF_ACMPEQ = 165, IF_ACMPNE = 166, GOTO = 167, JSR = 168, RET = 169, TABLESWITCH = 170,
  LOOKUPSWITCH = 171, IRETURN = 172, LRETURN = 173, FRETURN = 174, DRETURN = 175, ARETURN = 176, RETURN = 177,
  GETSTATIC = 178, PUTSTATIC = 179, GETFIELD = 180, PUTFIELD = 181, INVOKEVIRTUAL = 182, INVOKESPECIAL = 183,
  INVOKESTATIC = 184, INVOKEINTERFACE = 185, INVOKEDYNAMIC = 186, NEW = 187, NEWARRAY = 188, ANEWARRAY = 189,
  ARRAYLENGTH = 190, ATHROW = 191, CHECKCAST = 192, INSTANCEOF = 193, MONITORENTER = 194, MONITOREXIT = 195,
  WIDE = 196, MULTIANEWARRAY = 197, IFNULL = 198, IFNONNULL = 199, GOTO_W = 200, JSR_W = 201,
};

// Kinds: I (int and the narrow types), J, F, D, A (a reference); T, a local that holds nothing usable.
int size_of(char k) { return k == 'J' || k == 'D' ? 2 : 1; }
char kind_of(char d) {
  switch (d) {
    case 'J': return 'J'; case 'F': return 'F'; case 'D': return 'D'; case 'L': case '[': return 'A'; case 'V': return 'V';
    default: return 'I';
  }
}
ValType vt(char k) { return k == 'J' ? I64 : k == 'F' ? F32 : k == 'D' ? F64 : I32; }

// "(ILjava/lang/String;[J)V": the arguments' kinds and the result's (V for none).
bool parse_descriptor(const std::string& d, std::vector<char>& args, char& ret) {
  if (d.empty() || d[0] != '(') return false;
  size_t i = 1;
  while (i < d.size() && d[i] != ')') {
    char k = kind_of(d[i]);
    while (d[i] == '[') i++;
    if (d[i] == 'L') { i = d.find(';', i); if (i == std::string::npos) return false; }
    i++;
    args.push_back(k);
  }
  if (i + 1 >= d.size()) return false;
  ret = kind_of(d[i + 1]);
  return true;
}

struct Insn {
  int bci = 0, length = 1;
  uint8_t op = 0;
  int a = 0, b = 0;                            // local index, constant, increment, branch target, dimensions
  std::vector<std::pair<int32_t, int>> cases;  // switches: (key, target); `a` is the default
  std::vector<char> pops;                      // what a field or invoke instruction takes, bottom first
  char push = 0;                               // and what it leaves (0: nothing)
  int foff = -1;                               // getfield / putfield compiled inline: the field's offset
  char ft = 0;                                 // and its descriptor's first character
};

struct St {
  std::vector<char> stack, locals;
};

int32_t s16(const uint8_t* p) { return (int16_t) ((p[0] << 8) | p[1]); }
int32_t s32(const uint8_t* p) { return (int32_t) (((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3]); }

// The fixed stack effect of an opcode, "pops>pushes"; nullptr when it has none (locals, shuffles, ...).
const char* effect_of(uint8_t op) {
  switch (op) {
    case NOP: case GOTO: case IINC: return ">";
    case ACONST_NULL: case NEW: return ">A";
    case LCONST_0: case LCONST_1: return ">J";
    case DCONST_0: case DCONST_1: return ">D";
    case BIPUSH: case SIPUSH: return ">I";
    case IALOAD: case BALOAD: case CALOAD: case SALOAD: return "AI>I";
    case LALOAD: return "AI>J"; case FALOAD: return "AI>F"; case DALOAD: return "AI>D"; case AALOAD: return "AI>A";
    case IASTORE: case BASTORE: case CASTORE: case SASTORE: return "AII>";
    case LASTORE: return "AIJ>"; case FASTORE: return "AIF>"; case DASTORE: return "AID>"; case AASTORE: return "AIA>";
    case IADD: case ISUB: case IMUL: case IDIV: case IREM: case ISHL: case ISHR: case IUSHR: case IAND: case IOR: case IXOR: return "II>I";
    case LADD: case LSUB: case LMUL: case LDIV: case LREM: case LAND: case LOR: case LXOR: return "JJ>J";
    case LSHL: case LSHR: case LUSHR: return "JI>J";
    case FADD: case FSUB: case FMUL: case FDIV: case FREM: return "FF>F";
    case DADD: case DSUB: case DMUL: case DDIV: case DREM: return "DD>D";
    case INEG: case I2B: case I2C: case I2S: return "I>I";
    case LNEG: return "J>J"; case FNEG: return "F>F"; case DNEG: return "D>D";
    case I2L: return "I>J"; case I2F: return "I>F"; case I2D: return "I>D";
    case L2I: return "J>I"; case L2F: return "J>F"; case L2D: return "J>D";
    case F2I: return "F>I"; case F2L: return "F>J"; case F2D: return "F>D";
    case D2I: return "D>I"; case D2L: return "D>J"; case D2F: return "D>F";
    case LCMP: return "JJ>I"; case FCMPL: case FCMPG: return "FF>I"; case DCMPL: case DCMPG: return "DD>I";
    case IF_ICMPEQ: case IF_ICMPEQ + 1: case IF_ICMPEQ + 2: case IF_ICMPEQ + 3: case IF_ICMPEQ + 4: case IF_ICMPLE: return "II>";
    case IF_ACMPEQ: case IF_ACMPNE: return "AA>";
    case IFNULL: case IFNONNULL: case ATHROW: case MONITORENTER: case MONITOREXIT: case ARETURN: return "A>";
    case TABLESWITCH: case LOOKUPSWITCH: case IRETURN: return "I>";
    case LRETURN: return "J>"; case FRETURN: return "F>"; case DRETURN: return "D>"; case RETURN: return ">";
    case NEWARRAY: case ANEWARRAY: return "I>A";
    case ARRAYLENGTH: return "A>I"; case CHECKCAST: return "A>A"; case INSTANCEOF: return "A>I";
    default:
      if (op >= ICONST_M1 && op <= ICONST_5) return ">I";
      if (op >= FCONST_0 && op <= FCONST_2) return ">F";
      if (op >= IFEQ && op <= IFLE) return "I>";
      return nullptr;
  }
}

bool is_branch(uint8_t op) { return (op >= IFEQ && op <= IF_ACMPNE) || op == GOTO || op == IFNULL || op == IFNONNULL; }
bool ends_flow(uint8_t op) {
  return op == GOTO || op == TABLESWITCH || op == LOOKUPSWITCH || (op >= IRETURN && op <= RETURN) || op == ATHROW;
}
bool is_member(uint8_t op) { return op >= GETSTATIC && op <= INVOKEDYNAMIC; }

class Translator {
 public:
  explicit Translator(const MethodIn& m) : m_(m) {}

  Translated run() {
    Translated t;
    if (!decode(t.why) || !signature(t.why) || !infer(t.why) || !emit(t.why)) return t;
    t.ok = true;
    t.type = type_;
    t.locals = locals_;
    t.body = body_;
    t.monitors = monitors_;
    t.sites = sites_;
    return t;
  }

 private:
  enum { P_FRAME = 0, P_LOCALS = 1, P_POLL = 2, P_SB = 3, P_ASYNC = 4 };
  enum { R_OP = 1, R_POLL = 2, R_THROW = 3, R_HANDLER = 4, R_BAIL = 5, R_INVOKE = 6 };
  const MethodIn& m_;
  std::vector<Insn> insns_;
  std::map<int, size_t> at_;  // bci -> instruction index
  std::vector<char> args_;    // the arguments' kinds, the receiver included
  char ret_ = 'V';
  FuncType type_;
  std::map<int, St> pre_;     // bci -> the state before it
  std::vector<ValType> locals_;
  std::map<std::pair<int, char>, uint32_t> local_of_, stack_of_, tmp_of_;
  uint32_t pc_ = 0, exc_bci_ = 0, r_ = 0, ta_ = 0, ti_ = 0, tw_ = 0, tk_ = 0;
  int monitors_ = 0;
  Bytes body_;

  static std::string at(int bci) { return " at bci " + std::to_string(bci); }

  // ---- decoding
  bool decode(std::string& why) {
    const uint8_t* c = m_.code;
    int n = m_.code_length;
    for (int bci = 0; bci < n;) {
      Insn i;
      i.bci = bci;
      uint8_t op = i.op = c[bci];
      if (op == WIDE) {
        if (bci + 1 >= n) { why = "truncated wide" + at(bci); return false; }
        op = i.op = c[bci + 1];
        i.a = (c[bci + 2] << 8) | c[bci + 3];
        if (op == IINC) { i.b = s16(c + bci + 4); i.length = 6; }
        else if ((op >= ILOAD && op <= ALOAD) || (op >= ISTORE && op <= ASTORE)) i.length = 4;
        else { why = "wide " + std::to_string(op) + at(bci); return false; }
      } else if (op == BIPUSH) { i.a = (int8_t) c[bci + 1]; i.length = 2; }
      else if (op == SIPUSH) { i.a = s16(c + bci + 1); i.length = 3; }
      else if (op == LDC || op == NEWARRAY) { i.a = c[bci + 1]; i.length = 2; }
      else if (op == LDC_W || op == LDC2_W) i.length = 3;
      else if ((op >= ILOAD && op <= ALOAD) || (op >= ISTORE && op <= ASTORE)) { i.a = c[bci + 1]; i.length = 2; }
      else if (op == IINC) { i.a = c[bci + 1]; i.b = (int8_t) c[bci + 2]; i.length = 3; }
      else if (is_branch(op)) { i.b = bci + s16(c + bci + 1); i.length = 3; }
      else if (op == GOTO_W) { i.op = GOTO; i.b = bci + s32(c + bci + 1); i.length = 5; }
      else if (op == TABLESWITCH || op == LOOKUPSWITCH) {
        int p = (bci + 4) & ~3;
        i.a = bci + s32(c + p);
        if (op == TABLESWITCH) {
          int32_t lo = s32(c + p + 4), hi = s32(c + p + 8);
          for (int64_t k = lo; k <= hi; k++) i.cases.push_back({(int32_t) k, bci + s32(c + p + 12 + 4 * (int) (k - lo))});
          i.length = p + 12 + 4 * (int) ((int64_t) hi - lo + 1) - bci;
        } else {
          int32_t np = s32(c + p + 4);
          for (int k = 0; k < np; k++) i.cases.push_back({s32(c + p + 8 + 8 * k), bci + s32(c + p + 12 + 8 * k)});
          i.length = p + 8 + 8 * np - bci;
        }
      } else if (is_member(op)) {
        i.length = op == INVOKEINTERFACE || op == INVOKEDYNAMIC ? 5 : 3;
        std::string d;
        if (!m_.member || !m_.member(bci, d)) { why = "no descriptor for " + std::to_string(op) + at(bci); return false; }
        if (op <= PUTFIELD) {
          char k = kind_of(d[0]);
          if (op == GETFIELD) i.pops = {'A'};
          if (op == PUTFIELD) i.pops = {'A', k};
          if (op == PUTSTATIC) i.pops = {k};
          if (op == GETSTATIC || op == GETFIELD) i.push = k;
          int off;
          if ((op == GETFIELD || op == PUTFIELD) && m_.field && m_.field(bci, off)) { i.foff = off; i.ft = d[0]; }
        } else {
          std::vector<char> args;
          char r;
          if (!parse_descriptor(d, args, r)) { why = "descriptor " + d + at(bci); return false; }
          if (op != INVOKESTATIC && op != INVOKEDYNAMIC) i.pops.push_back('A');
          i.pops.insert(i.pops.end(), args.begin(), args.end());
          i.push = r == 'V' ? 0 : r;
        }
      } else if (op == NEW || op == ANEWARRAY || op == CHECKCAST || op == INSTANCEOF) i.length = 3;
      else if (op == MULTIANEWARRAY) { i.a = c[bci + 3]; i.length = 4; i.pops.assign(i.a, 'I'); i.push = 'A'; }
      else if (op == JSR || op == RET || op == JSR_W || op > JSR_W) { why = "opcode " + std::to_string(op) + at(bci); return false; }
      else i.length = 1;
      // The one-byte forms as their long ones: iload_2 is iload 2.
      if (i.op >= ILOAD_0 && i.op <= ALOAD_3) { i.a = (i.op - ILOAD_0) % 4; i.op = (uint8_t) (ILOAD + (i.op - ILOAD_0) / 4); }
      else if (i.op >= ISTORE_0 && i.op <= ASTORE_3) { i.a = (i.op - ISTORE_0) % 4; i.op = (uint8_t) (ISTORE + (i.op - ISTORE_0) / 4); }
      if (bci + i.length > n) { why = "truncated" + at(bci); return false; }
      at_[bci] = insns_.size();
      insns_.push_back(i);
      bci += i.length;
    }
    return true;
  }

  bool signature(std::string& why) {
    std::vector<char> args;
    if (!parse_descriptor(m_.descriptor, args, ret_)) { why = "descriptor " + m_.descriptor; return false; }
    if (!m_.is_static) args_.push_back('A');
    args_.insert(args_.end(), args.begin(), args.end());
    type_.params = {I32, I32, I32, I32, I32};
    type_.results = {I64};
    return true;
  }

  // ---- the state before every instruction: the operand stack's kinds (a long is ONE entry) and the locals'
  struct Shuffle { int k = 0; std::vector<int> out; };  // takes the top k entries, leaves them in this order
  bool shuffle(const Insn& i, const std::vector<char>& s, Shuffle& sh, std::string& why) {
    auto cat2 = [&](int back) { return size_of(s[s.size() - back]) == 2; };
    auto have = [&](size_t n) { return s.size() >= n; };
    bool ok = true;
    switch (i.op) {
      case POP: ok = have(1) && !cat2(1); sh = {1, {}}; break;
      case POP2: if (have(1) && cat2(1)) sh = {1, {}}; else { ok = have(2) && !cat2(2); sh = {2, {}}; } break;
      case DUP: ok = have(1) && !cat2(1); sh = {1, {0, 0}}; break;
      case DUP_X1: ok = have(2) && !cat2(1) && !cat2(2); sh = {2, {1, 0, 1}}; break;
      case DUP_X2:
        ok = have(2) && !cat2(1);
        if (ok && cat2(2)) sh = {2, {1, 0, 1}};
        else { ok = ok && have(3) && !cat2(2) && !cat2(3); sh = {3, {2, 0, 1, 2}}; }
        break;
      case DUP2: if (have(1) && cat2(1)) sh = {1, {0, 0}}; else { ok = have(2) && !cat2(2); sh = {2, {0, 1, 0, 1}}; } break;
      case DUP2_X1:
        if (have(2) && cat2(1)) { ok = !cat2(2); sh = {2, {1, 0, 1}}; }
        else { ok = have(3) && !cat2(1) && !cat2(2) && !cat2(3); sh = {3, {1, 2, 0, 1, 2}}; }
        break;
      case DUP2_X2:
        if (have(2) && cat2(1) && cat2(2)) sh = {2, {1, 0, 1}};
        else if (have(3) && cat2(1)) { ok = !cat2(2) && !cat2(3); sh = {3, {2, 0, 1, 2}}; }
        else if (have(3) && cat2(3)) { ok = !cat2(1) && !cat2(2); sh = {3, {1, 2, 0, 1, 2}}; }
        else { ok = have(4) && !cat2(1) && !cat2(2) && !cat2(3) && !cat2(4); sh = {4, {2, 3, 0, 1, 2, 3}}; }
        break;
      case SWAP: ok = have(2) && !cat2(1) && !cat2(2); sh = {2, {1, 0}}; break;
      default: return false;
    }
    if (!ok) why = "stack shapes for " + std::to_string(i.op) + at(i.bci);
    return ok;
  }

  bool effect(const Insn& i, St& st, std::string& why) {
    std::vector<char>& s = st.stack;
    auto pop = [&](char k) {
      if (s.empty() || s.back() != k) { why = std::string("expected ") + k + at(i.bci); return false; }
      s.pop_back();
      return true;
    };
    auto store = [&](int n, char k) {
      if (n + size_of(k) > (int) st.locals.size()) { why = "local " + std::to_string(n) + at(i.bci); return false; }
      if (n > 0 && size_of(st.locals[n - 1]) == 2) st.locals[n - 1] = 'T';
      st.locals[n] = k;
      if (size_of(k) == 2) st.locals[n + 1] = 'T';
      return true;
    };
    uint8_t op = i.op;
    if (const char* e = effect_of(op)) {
      const char* gt = strchr(e, '>');
      for (const char* p = gt - 1; p >= e; p--) if (!pop(*p)) return false;
      for (const char* p = gt + 1; *p; p++) s.push_back(*p);
      return true;
    }
    if (i.op >= ILOAD && i.op <= ALOAD) {
      char k = "IJFDA"[i.op - ILOAD];
      if (i.a >= (int) st.locals.size() || st.locals[i.a] != k) { why = std::string("local not ") + k + at(i.bci); return false; }
      s.push_back(k);
      return true;
    }
    if (i.op >= ISTORE && i.op <= ASTORE) { char k = "IJFDA"[i.op - ISTORE]; return pop(k) && store(i.a, k); }
    if (op == LDC || op == LDC_W || op == LDC2_W) {
      char k; int64_t v;
      if (!m_.constant || !m_.constant(i.bci, k, v)) { why = "constant" + at(i.bci); return false; }
      s.push_back(k);
      return true;
    }
    if (is_member(op) || op == MULTIANEWARRAY) {
      for (auto p = i.pops.rbegin(); p != i.pops.rend(); ++p) if (!pop(*p)) return false;
      if (i.push) s.push_back(i.push);
      return true;
    }
    Shuffle sh;
    if (shuffle(i, s, sh, why)) {
      std::vector<char> taken(s.end() - sh.k, s.end());
      s.resize(s.size() - sh.k);
      for (int x : sh.out) s.push_back(taken[x]);
      return true;
    }
    if (why.empty()) why = "no stack effect for " + std::to_string(op) + at(i.bci);
    return false;
  }

  static std::vector<int> targets(const Insn& i) {
    std::vector<int> t;
    if (is_branch(i.op)) t.push_back(i.b);
    if (i.op == TABLESWITCH || i.op == LOOKUPSWITCH) { t.push_back(i.a); for (auto& c : i.cases) t.push_back(c.second); }
    return t;
  }

  std::vector<int> work_;
  std::set<int> queued_;
  bool merge(int bci, const St& st, std::string& why) {
    if (!at_.count(bci)) { why = "branch into an instruction" + at(bci); return false; }
    auto it = pre_.find(bci);
    bool changed = false;
    if (it == pre_.end()) { pre_[bci] = st; changed = true; }
    else {
      if (it->second.stack != st.stack) { why = "stack kinds differ" + at(bci); return false; }
      for (size_t n = 0; n < st.locals.size(); n++)
        if (it->second.locals[n] != st.locals[n] && it->second.locals[n] != 'T') { it->second.locals[n] = 'T'; changed = true; }
    }
    if (changed && queued_.insert(bci).second) work_.push_back(bci);
    return true;
  }

  bool infer(std::string& why) {
    St start;
    start.locals.assign(m_.max_locals, 'T');
    int n = 0;
    for (char k : args_) {
      if (n + size_of(k) > m_.max_locals) { why = "arguments beyond max_locals"; return false; }
      start.locals[n] = k;
      n += size_of(k);
    }
    if (!merge(0, start, why)) return false;
    while (!work_.empty()) {
      int bci = work_.back();
      work_.pop_back();
      queued_.erase(bci);
      St s = pre_.at(bci);
      const Insn& i = insns_[at_.at(bci)];
      for (const Handler& h : m_.handlers)
        if (bci >= h.start && bci < h.end && !merge(h.handler, St{{'A'}, s.locals}, why)) return false;
      if (!effect(i, s, why)) return false;
      for (int t : targets(i)) if (!merge(t, s, why)) return false;
      if (!ends_flow(i.op)) {
        if (at_.at(bci) + 1 >= insns_.size()) { why = "falls off the code"; return false; }
        if (!merge(insns_[at_.at(bci) + 1].bci, s, why)) return false;
      }
    }
    return true;
  }

  // ---- emission
  // A callee in place (pure_): its wasm locals are the root's, shared by the callees at the same depth.
  bool pure_ = false, live_ = true, refuse_ = false, returned_ = false;
  Translator* root_ = this;
  int depth_ = 0;                                   // calls between the root and this
  int base_ = 0, open_ = 0;                         // labels open around its code, and by it (nest_ aside)
  int fail_level_ = 0, done_level_ = 0;             // labels: the real call, the call's end
  uint32_t result_ = 0;
  std::map<int, int> level_of_;                     // forward branch targets
  std::set<int> reached_;
  std::map<std::pair<std::pair<int, int>, std::pair<int, char>>, uint32_t> pool_;  // the root's: (depth, role), (n, kind)
  std::set<uint32_t> refused_;                      // the root's: not to be tried again
  int site_bytes_ = 0, inlined_bytes_ = 0;          // the root's: bytecodes in place at this call, and in all
  bool over_budget_ = false;
  static constexpr int max_depth = 5, max_site_bytes = 160, max_inlined_bytes = 4000;
  uint32_t pooled(int role, int n, char k) {
    auto key = std::make_pair(std::make_pair(depth_, role), std::make_pair(n, k));
    auto it = root_->pool_.find(key);
    if (it != root_->pool_.end()) return it->second;
    return root_->pool_[key] = root_->new_local(vt(k));
  }

  uint32_t new_local(ValType v) { locals_.push_back(v); return (uint32_t) (type_.params.size() + locals_.size() - 1); }
  uint32_t keyed(std::map<std::pair<int, char>, uint32_t>& m, int n, char k) {
    auto key = std::make_pair(n, k);
    auto it = m.find(key);
    if (it != m.end()) return it->second;
    return m[key] = new_local(vt(k));
  }
  uint32_t local(int n, char k) { return pure_ ? pooled(0, n, k) : keyed(local_of_, n, k); }
  uint32_t slot(int idx, char k) { return pure_ ? pooled(1, idx, k) : keyed(stack_of_, idx, k); }
  uint32_t tmp(int j, char k) { return pure_ ? pooled(2, j, k) : keyed(tmp_of_, j, k); }

  void u8(uint8_t b) { body_.u8(b); }
  void get(uint32_t l) { u8(op::local_get); body_.u32(l); }
  void set(uint32_t l) { u8(op::local_set); body_.u32(l); }
  void i32c(int32_t v) { u8(op::i32_const); body_.s32(v); }
  void i64c(int64_t v) { u8(op::i64_const); body_.s64(v); }
  void mem(uint8_t o, uint32_t align, uint32_t offset) { u8(o); body_.u32(align); body_.u32(offset); }
  void call(uint32_t f) { u8(op::call); body_.u32(f); }
  void sat(uint32_t sub) { u8(op::prefix_fc); body_.u32(sub); }

  static uint8_t load_op(char k) { return k == 'J' ? op::i64_load : k == 'F' ? op::f32_load : k == 'D' ? op::f64_load : op::i32_load; }
  static uint8_t store_op(char k) { return k == 'J' ? op::i64_store : k == 'F' ? op::f32_store : k == 'D' ? op::f64_store : op::i32_store; }

  static int words(const std::vector<char>& s, size_t n) { int w = 0; for (size_t x = 0; x < n; x++) w += size_of(s[x]); return w; }
  // Frame addresses: a stack entry, the next free stack word (tos), a local.
  void addr_stack(const std::vector<char>& s, int idx) { get(P_SB); i32c(4 * (words(s, idx) + size_of(s[idx]))); u8(op::i32_sub); }
  void tos(const std::vector<char>& s) { get(P_SB); i32c(4 * (words(s, s.size()) + 1)); u8(op::i32_sub); }
  void addr_local(int n, char k) {
    get(P_LOCALS);
    int off = 4 * (n + size_of(k) - 1);
    if (off) { i32c(off); u8(op::i32_sub); }
  }

  // Stack entry idx of state s onto the wasm stack; and the wasm stack's top into entry idx.
  void read(const std::vector<char>& s, int idx) {
    if (s[idx] == 'A' && !pure_) { addr_stack(s, idx); mem(op::i32_load, 2, 0); }
    else get(slot(idx, s[idx]));
  }
  void write(const std::vector<char>& s, int idx) {
    if (s[idx] == 'A' && !pure_) { set(tw_); addr_stack(s, idx); get(tw_); mem(op::i32_store, 2, 0); }
    else set(slot(idx, s[idx]));
  }
  void spill(const std::vector<char>& s, size_t from) {
    for (size_t x = from; x < s.size(); x++) if (s[x] != 'A') { addr_stack(s, (int) x); get(slot((int) x, s[x])); mem(store_op(s[x]), 2, 0); }
  }
  void reload(const std::vector<char>& s, size_t from) {
    for (size_t x = from; x < s.size(); x++) if (s[x] != 'A') { addr_stack(s, (int) x); mem(load_op(s[x]), 2, 0); set(slot((int) x, s[x])); }
  }

  // Control: the dispatch loop holds one block per leader and the exception block; code nests ifs.
  std::vector<int> leaders_;
  std::map<int, int> block_of_;
  int blocks_ = 0, exc_block_ = 0, cur_ = 0, nest_ = 0;
  void open_if() { u8(op::if_); u8(op::void_); nest_++; }
  void close() { u8(op::end); nest_--; }
  void to_block(int b) { i32c(b); set(pc_); u8(op::br); body_.u32((uint32_t) (blocks_ - 1 - cur_ + nest_)); }
  void exc(int bci) {
    // A method with handlers writes its locals to the frame here: the lookup (jit_handler) may unwind,
    // and the exception block does not know which site's locals are live.
    if (!m_.handlers.empty() && locals_now_ != nullptr) spill_locals(*locals_now_);
    i32c(bci); set(exc_bci_); to_block(exc_block_);
  }
  // A safepoint poll (back-edges): the polling word read relaxed, as aot_poll_armed; the helper does the rest.
  void poll(int bci, int target, const std::vector<char>& s) {
    get(P_POLL); mem(op::i32_load, 2, 0); i32c((int32_t) m_.poll_bit); u8(op::i32_and);
    open_if();
    get(P_FRAME); i32c(bci); tos(s); call(m_.poll); set(r_);
    unwound(R_POLL, target, *locals_now_, s, s.size(), s);
    get(r_); u8(op::i32_eqz);
    open_if(); exc(bci); close();
    close();
  }
  void jump(int target, int bci, const std::vector<char>& after) {
    if (pure_) { reached_.insert(target); br_level(level_of_.at(target)); return; }
    if (target <= bci) poll(bci, target, after);
    to_block(block_of_.at(target));
  }
  template <typename A, typename B> void throw_(int bci, int kind, A a, B b, const std::vector<char>& s) {
    if (pure_) { fail(); return; }
    get(P_FRAME); i32c(bci); i32c(kind); a(); b(); tos(s); call(m_.throw_);
    unwound(R_THROW, bci, *locals_now_, s, 0, s);
    exc(bci);
  }
  // The whole state into the frame, and the interpreter finishes the method from bci.
  void bail(int bci, const St& st) {
    spill_locals(st.locals);
    spill(st.stack, 0);
    get(P_FRAME); i32c(bci); tos(st.stack); call(m_.bail);
    i64c(0); u8(op::return_);  // unwinding or not: jit_bail set `bailed`, and a rewind calls it again
  }
  // After a helper call: if the thread is unwinding (a snapshot parks it), the state into the frame (the
  // locals of these kinds, the stack's first `n` entries of s) and what to resume (kind, bci, the top of
  // stack of `t`) into the JitFrame, and out.
  const std::vector<char>* locals_now_ = nullptr;
  void unwound(int kind, int bci, const std::vector<char>& locals, const std::vector<char>& s, size_t n,
               const std::vector<char>& t, bool bci_in_local = false) {
    // The site: an index into the method's site table (its bci and top of stack: jit_resume's); the
    // spill, shared by every site with the same kinds, is emitted once after the loop.
    int site = (int) sites_.size();
    sites_.push_back({kind, bci_in_local ? -1 : bci, words(t, t.size()) + 1});
    get(P_ASYNC); mem(op::i32_load, 2, 0);
    open_if();
    std::string key;
    for (char k : locals) key += k == 'A' ? 'T' : k;
    key += '|';
    for (size_t x = 0; x < n && x < s.size(); x++) key += s[x];
    auto it = spill_of_.find(key);
    int id;
    if (it != spill_of_.end()) id = it->second;
    else {
      id = (int) spills_.size();
      spill_of_[key] = id;
      spills_.push_back({locals, std::vector<char>(s.begin(), s.begin() + (long) std::min(n, s.size()))});
    }
    site_spill_.push_back(id);
    i32c(site); set(spill_id_);
    u8(op::br); body_.u32((uint32_t) (blocks_ - cur_ + nest_));  // out of the loop, to the spills
    close();
  }
  std::map<std::string, int> spill_of_;
  std::vector<std::pair<std::vector<char>, std::vector<char>>> spills_;  // (locals, stack) to write
  uint32_t spill_id_ = 0;  // the site, while unwinding
  std::vector<Site> sites_;
  std::vector<int> site_spill_;
  void spill_locals(const std::vector<char>& locals) {
    for (size_t n = 0; n < locals.size(); n++) {
      char k = locals[n];
      if (k == 'A' || k == 'T') continue;
      addr_local((int) n, k); get(local((int) n, k)); mem(store_op(k), 2, 0);
    }
  }
  // Called again while rewinding: the helper it was in (Asyncify restores it, arguments included), then
  // the interpreter from there.
  void rewind_prologue() {
    get(P_ASYNC); mem(op::i32_load, 2, 0); i32c(2); u8(op::i32_eq);
    open_if();
    i32c(0); set(r_);
    get(P_FRAME); call(m_.site_kind); set(ti_);
    auto when = [&](int kind) { get(ti_); i32c(kind); u8(op::i32_eq); open_if(); };
    when(R_OP); get(P_FRAME); i32c(0); i32c(0); i32c(0); call(m_.op); set(r_); close();
    when(R_INVOKE); get(P_FRAME); i32c(0); i32c(0); i32c(0); i32c(0); call(m_.invoke); set(r_); close();
    when(R_POLL); get(P_FRAME); i32c(0); i32c(0); call(m_.poll); set(r_); close();
    when(R_THROW); get(P_FRAME); i32c(0); i32c(0); i32c(0); i32c(0); i32c(0); call(m_.throw_); close();
    when(R_HANDLER); get(P_FRAME); i32c(0); call(m_.handler); set(r_); close();
    when(R_BAIL); get(P_FRAME); i32c(0); i32c(0); call(m_.bail); close();
    get(P_FRAME); get(r_); call(m_.resume);
    i64c(0); u8(op::return_);
    close();
  }

  // A bytecode the helper runs on the frame: its operands into the frame, its results back.
  void helper(const Insn& i, const St& pre, const std::vector<char>& post, size_t taken) {
    if (pure_) { leave(); return; }
    size_t base = pre.stack.size() - taken;
    spill(pre.stack, base);
    get(P_FRAME); i32c(i.bci); i32c(i.op); tos(pre.stack); call(m_.op); set(r_);
    unwound(R_OP, i.bci, pre.locals, pre.stack, base, post);
    get(r_); u8(op::i32_eqz); open_if(); exc(i.bci); close();
    if (i.op == MONITORENTER) { get(r_); i32c(2); u8(op::i32_eq); open_if(); bail(i.bci, pre); close(); }
    reload(post, base);
  }
  // ---- what the VM has resolved, in place of the helper (WjitInline). ta_: the object; tk_: its class.
  void otherwise() { u8(op::else_); }
  void klass_of(uint32_t ref) { get(ref); mem(op::i32_load, 2, (uint32_t) m_.layout.klass); }
  void oop_at(uint32_t address) { i32c((int32_t) address); mem(op::i32_load, 2, 0); }
  static bool is_ref(char t) { return t == 'L' || t == '['; }
  // The card of the address in local a, which has just been given a reference (Serial's post barrier).
  void card_mark(uint32_t a) {
    get(a); i32c(m_.layout.card_shift); u8(op::i32_shr_u); i32c((int32_t) m_.layout.card_base); u8(op::i32_add);
    i32c(0); mem(op::i32_store8, 0, 0);
  }
  // tk_ (a class) has r.a among its supers, as far as two loads tell: exact when r.c, else a hit only.
  void class_check(const WjitInline& r) {
    get(tk_); mem(op::i32_load, 2, r.b); i32c((int32_t) r.a); u8(op::i32_eq);
    if (!r.c) { get(tk_); i32c((int32_t) r.a); u8(op::i32_eq); u8(op::i32_or); }
  }
  // A call whose target is known: target as WjitInline's a; the arguments are the stack's last `taken`.
  void invoke(const Insn& i, const St& pre, const std::vector<char>& post, uint32_t target) {
    if (pure_) { leave(); return; }
    size_t base = pre.stack.size() - i.pops.size();
    spill(pre.stack, base);
    get(P_FRAME); i32c(i.bci); i32c((int32_t) target);
    if (i.op == INVOKESTATIC) i32c(1); else read(pre.stack, (int) base);
    tos(pre.stack); call(m_.invoke); set(r_);
    unwound(R_INVOKE, i.bci, pre.locals, pre.stack, base, post);
    get(r_); u8(op::i32_eqz); open_if(); exc(i.bci); close();
    reload(post, base);
  }
  // ---- a callee in place of its call (bytecode_jit.hpp). Labels are known by their level: how many are open
  // inside them, from the call in the root.
  void br_level(int level) { u8(op::br); body_.u32((uint32_t) (base_ + open_ + nest_ - level)); }
  void fail() { br_level(fail_level_); }                          // the real call does it
  void leave() { if (nest_ > 0) fail(); else refuse_ = true; }    // the uncommon case of something; or all of it
  // The code from i on runs straight to an athrow: a path to leave to the real call.
  bool throws(const Insn& i) const {
    for (size_t x = at_.at(i.bci); x < insns_.size(); x++) {
      if (insns_[x].op == ATHROW) return true;
      if (ends_flow(insns_[x].op) || is_branch(insns_[x].op)) return false;
    }
    return false;
  }

  // The call i, its target r.m's own code in place; false: nothing emitted.
  bool in_caller(const Insn& i, const St& pre, const std::vector<char>& post, const WjitInline& r) {
    if (!m_.callee || r.m == 0 || root_->refused_.count(r.m)) return false;
    size_t mark = body_.b.size();
    uint32_t res = 0;
    if (pure_) {
      u8(op::block); u8(op::void_);
      int level = base_ + open_ + nest_ + 1;
      if (!callee(i, pre, r, level, fail_level_, level, res)) { body_.b.resize(mark); return false; }
      u8(op::end);
      if (i.push) { get(res); write(post, (int) post.size() - 1); }
      return true;
    }
    site_bytes_ = 0;
    for (int k = 0; k < 3; k++) { u8(op::block); u8(op::void_); }  // 1 the end, 2 returned, 3 the real call
    if (!callee(i, pre, r, 3, 3, 2, res)) { body_.b.resize(mark); return false; }
    inlined_bytes_ += site_bytes_;
    u8(op::end);
    nest_ += 2;
    invoke(i, pre, post, r.a);
    nest_ -= 2;
    u8(op::br); body_.u32(1);
    u8(op::end);
    if (i.push) { get(res); write(post, (int) post.size() - 1); }
    u8(op::end);
    return true;
  }
  bool callee(const Insn& i, const St& pre, const WjitInline& r, int base, int fail, int done, uint32_t& res) {
    std::shared_ptr<MethodIn> in = m_.callee(r.m);
    if (!in) { root_->refused_.insert(r.m); return false; }
    Translator& root = *root_;
    if (depth_ >= max_depth || root.site_bytes_ + in->code_length > max_site_bytes || root.inlined_bytes_ + root.site_bytes_ > max_inlined_bytes) {
      root.over_budget_ = true;
      return false;
    }
    root.site_bytes_ += in->code_length;
    bool over = root.over_budget_;
    root.over_budget_ = false;
    Translator sub(*in);
    sub.pure_ = true;
    sub.root_ = root_;
    sub.depth_ = depth_ + 1;
    sub.base_ = base; sub.fail_level_ = fail; sub.done_level_ = done;
    sub.ta_ = ta_; sub.ti_ = ti_; sub.tw_ = tw_; sub.tk_ = tk_; sub.r_ = r_;
    std::string why;
    bool ok = in->handlers.empty() && sub.decode(why) && sub.signature(why) && sub.args_ == i.pops &&
              (sub.ret_ == 'V' ? 0 : sub.ret_) == i.push && ((r.a & 1) == 0 || i.op == INVOKESTATIC || m_.layout.klass >= 0) &&
              sub.infer(why);
    if (ok) {
      sub.result_ = i.push ? sub.pooled(3, 0, i.push) : 0;
      int at = (int) (pre.stack.size() - i.pops.size()), n = 0;
      for (size_t j = 0; j < i.pops.size(); j++) {
        read(pre.stack, at + (int) j); set(sub.local(n, i.pops[j]));
        n += size_of(i.pops[j]);
      }
      if (i.op != INVOKESTATIC) {
        get(sub.local(0, 'A')); u8(op::i32_eqz); u8(op::br_if); body_.u32((uint32_t) (base - fail));
        if (r.a & 1) {  // the receiver's method is the expected one
          klass_of(sub.local(0, 'A')); mem(op::i32_load, 2, r.a - 1); i32c((int32_t) r.m); u8(op::i32_ne);
          u8(op::br_if); body_.u32((uint32_t) (base - fail));
        }
      }
      ok = sub.pure();
    }
    if (!ok && !root.over_budget_) root.refused_.insert(r.m);
    root.over_budget_ = root.over_budget_ || over;
    if (!ok) return false;
    body_.bytes(sub.body_);
    res = sub.result_;
    return true;
  }
  // A callee's code: forward branches only, as blocks that end at their targets.
  bool pure() {
    std::set<int> to;
    for (const Insn& i : insns_) {
      if (!pre_.count(i.bci)) continue;
      for (int t : targets(i)) { if (t <= i.bci) return false; to.insert(t); }
    }
    open_ = (int) to.size();
    int level = base_ + open_;
    for (int t : to) { level_of_[t] = level--; u8(op::block); u8(op::void_); }
    for (const Insn& i : insns_) {
      if (to.count(i.bci)) { u8(op::end); open_--; if (reached_.count(i.bci)) live_ = true; }
      if (!live_ || !pre_.count(i.bci)) continue;
      if (!pure_insn(i) || refuse_ || nest_ != 0) return false;
    }
    u8(op::unreachable);
    return returned_;
  }
  bool pure_insn(const Insn& i) {
    const St& pre = pre_.at(i.bci);
    auto cold = [&] { fail(); live_ = false; return true; };
    auto stop = [&] { return throws(i) ? cold() : false; };
    WjitInline r{};
    auto resolved = [&] { return m_.resolved && m_.resolved(i.bci, r) ? r.kind : 0; };
    std::string why;
    uint8_t o = i.op;
    switch (o) {
      case ATHROW: return cold();
      case IRETURN: case LRETURN: case FRETURN: case DRETURN: case ARETURN: {
        read(pre.stack, (int) pre.stack.size() - 1);
        // As jit_run gives the caller a result of the narrow types.
        switch (m_.descriptor[m_.descriptor.find(')') + 1]) {
          case 'Z': i32c(1); u8(op::i32_and); break;
          case 'B': u8(op::i32_extend8_s); break;
          case 'C': i32c(0xffff); u8(op::i32_and); break;
          case 'S': u8(op::i32_extend16_s); break;
          default: break;
        }
        set(result_);
      }
      [[fallthrough]];
      case RETURN: br_level(done_level_); live_ = false; returned_ = true; return true;
      // What writes, allocates or locks.
      case IASTORE: case LASTORE: case FASTORE: case DASTORE: case AASTORE: case BASTORE: case CASTORE: case SASTORE:
      case NEWARRAY: case ANEWARRAY: case MULTIANEWARRAY: case MONITORENTER: case MONITOREXIT: return stop();
      case NEW: case PUTFIELD: case PUTSTATIC: case INVOKEINTERFACE: case INVOKEDYNAMIC:
        return resolved() == WJIT_COLD ? cold() : stop();
      case GETFIELD:
        if (i.foff >= 0) return insn(i, why);
        return resolved() == WJIT_COLD ? cold() : stop();
      case GETSTATIC: {
        int k = resolved();
        return k == WJIT_STATIC ? insn(i, why) : k == WJIT_COLD ? cold() : stop();
      }
      case LDC: case LDC_W: {
        char k; int64_t v;
        if (!m_.constant(i.bci, k, v)) return false;
        if (k != 'A') return insn(i, why);
        int how = resolved();
        return how == WJIT_ELEMENT || how == WJIT_MIRROR ? insn(i, why) : how == WJIT_COLD ? cold() : stop();
      }
      case CHECKCAST: case INSTANCEOF: {  // an instanceof the two loads do not settle would often end in the real call
        int k = resolved();
        if (k == WJIT_COLD) return cold();
        return k == WJIT_CLASS && (o == CHECKCAST || r.c) ? insn(i, why) : stop();
      }
      case INVOKEVIRTUAL: case INVOKESPECIAL: case INVOKESTATIC: {
        int k = resolved();
        if (k == 0) return stop();
        if (k == WJIT_COLD) return cold();
        if (k != WJIT_CALL) return insn(i, why);
        St after = pre;
        if (!effect(i, after, why)) return false;
        return in_caller(i, pre, after.stack, r) ? true : stop();
      }
      default: return insn(i, why);
    }
  }
  // The bytecode compiled from what is resolved; false: nothing emitted, the caller does it.
  bool in_place(const Insn& i, const St& pre, const std::vector<char>& p) {
    const std::vector<char>& s = pre.stack;
    const Layout& l = m_.layout;
    int d = (int) s.size();
    // A reference's store into a resolved instance field.
    if (i.op == PUTFIELD && i.foff >= 0 && is_ref(i.ft) && l.card_shift > 0) {
      read(s, d - 2); set(ta_);
      null_check(i.bci, ta_, s);
      get(ta_); i32c(i.foff); u8(op::i32_add); set(ta_);
      get(ta_); read(s, d - 1); mem(op::i32_store, 2, 0);
      card_mark(ta_);
      return true;
    }
    if (i.op == AASTORE) {  // null, or exactly the array's element class
      if (l.klass < 0 || l.card_shift == 0) return false;
      read(s, d - 3); set(ta_); read(s, d - 2); set(ti_); read(s, d - 1); set(tw_);
      i32c(0); set(tk_);
      get(ta_);
      open_if();
      get(ti_); get(ta_); mem(op::i32_load, 2, (uint32_t) l.array_length); u8(op::i32_lt_u);
      open_if();
      get(tw_); u8(op::i32_eqz);
      u8(op::if_); u8(I32);
      i32c(1);
      u8(op::else_);
      klass_of(tw_); klass_of(ta_); mem(op::i32_load, 2, (uint32_t) l.element_klass); u8(op::i32_eq);
      u8(op::end);
      set(tk_);
      close();
      close();
      get(tk_);
      open_if();
      get(ta_); get(ti_); i32c(2); u8(op::i32_shl); u8(op::i32_add); i32c(l.base_a); u8(op::i32_add); set(ta_);
      get(ta_); get(tw_); mem(op::i32_store, 2, 0);
      card_mark(ta_);
      otherwise();
      helper(i, pre, p, 3);
      close();
      return true;
    }
    WjitInline r{};
    if (!m_.resolved || !m_.resolved(i.bci, r)) return false;
    switch (r.kind) {
      case WJIT_STATIC:
        if (i.op == PUTSTATIC) {
          if (is_ref(r.t)) {
            if (l.card_shift == 0) return false;
            oop_at(r.a); i32c((int32_t) r.b); u8(op::i32_add); set(ta_);
            get(ta_); read(s, d - 1); mem(op::i32_store, 2, 0);
            card_mark(ta_);
            return true;
          }
          oop_at(r.a); read(s, d - 1);
          if (r.t == 'Z') { i32c(1); u8(op::i32_and); }
          field_access(r.t, (int) r.b, true);
          return true;
        }
        oop_at(r.a); field_access(r.t, (int) r.b, false); write(p, d);
        return true;
      case WJIT_ELEMENT: oop_at(r.a); mem(op::i32_load, 2, r.b); write(p, d); return true;
      case WJIT_MIRROR: oop_at(r.a); write(p, d); return true;
      case WJIT_CLASS:
        if (l.klass < 0) return false;
        read(s, d - 1); set(ta_);
        if (i.op == CHECKCAST) {
          get(ta_);
          open_if();
          klass_of(ta_); set(tk_);
          class_check(r); u8(op::i32_eqz);
          open_if(); helper(i, pre, p, 1); close();
          close();
          return true;
        }
        get(ta_); u8(op::i32_eqz);
        open_if();
        i32c(0); write(p, d - 1);
        otherwise();
        klass_of(ta_); set(tk_);
        class_check(r);
        if (r.c) write(p, d - 1);
        else { open_if(); i32c(1); write(p, d - 1); otherwise(); helper(i, pre, p, 1); close(); }
        close();
        return true;
      case WJIT_NEW: {
        if (l.klass != 4 || l.tlab_top < 0 || r.b < 8 || r.b > 128 || r.b % 8 != 0) return false;
        get(P_FRAME); mem(op::i32_load, 2, 0); set(tk_);  // AotFrame's first word: the thread
        get(tk_); mem(op::i32_load, 2, (uint32_t) l.tlab_top); set(ta_);
        get(tk_); mem(op::i32_load, 2, (uint32_t) l.tlab_end); get(ta_); u8(op::i32_sub); i32c((int32_t) r.b); u8(op::i32_ge_u);
        open_if();
        get(tk_); get(ta_); i32c((int32_t) r.b); u8(op::i32_add); mem(op::i32_store, 2, (uint32_t) l.tlab_top);
        get(ta_); i32c((int32_t) l.mark); mem(op::i32_store, 2, 0);
        get(ta_); i32c((int32_t) r.a); mem(op::i32_store, 2, 4);
        for (uint32_t at = 8; at < r.b; at += 8) { get(ta_); i64c(0); mem(op::i64_store, 3, at); }
        u8(0xfe); u8(0x03); u8(0x00);  // atomic.fence: the object before any store that publishes it
        get(ta_); write(p, d);
        otherwise();
        helper(i, pre, p, 0);
        close();
        return true;
      }
      case WJIT_CALL: if (!in_caller(i, pre, p, r)) invoke(i, pre, p, r.a); return true;
      case WJIT_OBJECT_INIT:
        if (l.klass < 0) { invoke(i, pre, p, r.a); return true; }
        read(s, d - 1); set(ta_);
        klass_of(ta_); mem(op::i32_load8_u, 0, (uint32_t) l.klass_flags); i32c((int32_t) l.finalizer_bit); u8(op::i32_and);
        open_if(); invoke(i, pre, p, r.a); close();
        return true;
      case WJIT_GETTER: {
        if (l.klass < 0) return false;
        read(s, d - 1); set(ta_);
        null_check(i.bci, ta_, s);
        bool guarded = (r.a & 1) != 0;
        if (guarded) { klass_of(ta_); mem(op::i32_load, 2, r.a - 1); i32c((int32_t) r.b); u8(op::i32_eq); open_if(); }
        get(ta_); field_access(r.t, (int) r.c, false); write(p, d - 1);
        if (guarded) { otherwise(); invoke(i, pre, p, r.a); close(); }
        return true;
      }
      case WJIT_BITS:
        read(s, d - 1);
        u8(s[d - 1] == 'F' ? op::i32_reinterpret_f32 : s[d - 1] == 'D' ? op::i64_reinterpret_f64
           : s[d - 1] == 'I' ? op::f32_reinterpret_i32 : op::f64_reinterpret_i64);
        write(p, d - 1);
        return true;
      case WJIT_GET_CLASS:
        if (l.klass < 0) return false;
        read(s, d - 1); set(ta_);
        null_check(i.bci, ta_, s);
        klass_of(ta_); mem(op::i32_load, 2, (uint32_t) l.klass_mirror); mem(op::i32_load, 2, 0); write(p, d - 1);
        return true;
      default: return false;
    }
  }
  // A field of the type its descriptor starts with, at offset from the object on the wasm stack.
  void field_access(char t, int offset, bool store) {
    uint8_t o; uint32_t align;
    switch (t) {
      case 'Z': o = store ? op::i32_store8 : op::i32_load8_u; align = 0; break;
      case 'B': o = store ? op::i32_store8 : op::i32_load8_s; align = 0; break;
      case 'C': o = store ? op::i32_store16 : op::i32_load16_u; align = 1; break;
      case 'S': o = store ? op::i32_store16 : op::i32_load16_s; align = 1; break;
      case 'J': o = store ? op::i64_store : op::i64_load; align = 3; break;
      case 'F': o = store ? op::f32_store : op::f32_load; align = 2; break;
      case 'D': o = store ? op::f64_store : op::f64_load; align = 3; break;
      default: o = store ? op::i32_store : op::i32_load; align = 2; break;  // I, and a reference's load
    }
    mem(o, align, (uint32_t) offset);
  }
  void null_check(int bci, uint32_t ref, const std::vector<char>& s) {
    get(ref); u8(op::i32_eqz);
    open_if(); throw_(bci, 0, [&] { i32c(0); }, [&] { i32c(0); }, s); close();
  }
  // Array element: the null and bounds checks, then its address (without the base offset) on the stack.
  void element(int bci, const std::vector<char>& s, int arr, int idx, int shift) {
    read(s, arr); set(ta_);
    null_check(bci, ta_, s);
    read(s, idx); set(ti_);
    get(ti_); get(ta_); mem(op::i32_load, 2, (uint32_t) m_.layout.array_length); u8(op::i32_ge_u);
    open_if();
    throw_(bci, 1, [&] { get(ti_); }, [&] { get(ta_); mem(op::i32_load, 2, (uint32_t) m_.layout.array_length); }, s);
    close();
    get(ta_); get(ti_);
    if (shift) { i32c(shift); u8(op::i32_shl); }
    u8(op::i32_add);
  }

  bool emit(std::string& why) {
    std::set<int> lead{0};
    for (size_t k = 0; k < insns_.size(); k++) {
      for (int t : targets(insns_[k])) lead.insert(t);
      if ((ends_flow(insns_[k].op) || !targets(insns_[k]).empty()) && k + 1 < insns_.size()) lead.insert(insns_[k + 1].bci);
    }
    for (const Handler& h : m_.handlers) lead.insert(h.handler);
    for (int b : lead) if (pre_.count(b)) { block_of_[b] = (int) leaders_.size(); leaders_.push_back(b); }
    exc_block_ = (int) leaders_.size();
    blocks_ = exc_block_ + 1;
    pc_ = new_local(I32); exc_bci_ = new_local(I32); r_ = new_local(I32);
    ta_ = new_local(I32); ti_ = new_local(I32); tw_ = new_local(I32); tk_ = new_local(I32);
    rewind_prologue();
    // The primitive arguments into wasm locals; references stay in the frame.
    int n = 0;
    for (char k : args_) {
      if (k != 'A') { addr_local(n, k); mem(load_op(k), 2, 0); set(local(n, k)); }
      n += size_of(k);
    }
    // block $spill { loop { block_{n-1} { ... block_0 { br_table pc } code_0 } ... code_{n-1} } } spills
    spill_id_ = new_local(I32);
    u8(op::block); u8(op::void_);
    u8(op::loop); u8(op::void_);
    for (int k = 0; k < blocks_; k++) { u8(op::block); u8(op::void_); }
    get(pc_);
    u8(op::br_table);
    body_.u32((uint32_t) blocks_);
    for (int k = 0; k < blocks_; k++) body_.u32((uint32_t) k);
    body_.u32((uint32_t) (blocks_ - 1));
    for (int k = 0; k < exc_block_; k++) {
      u8(op::end);
      cur_ = k;
      int start = leaders_[k], stop = k + 1 < exc_block_ ? leaders_[k + 1] : m_.code_length;
      for (size_t x = at_.at(start); x < insns_.size() && insns_[x].bci < stop; x++) {
        if (!pre_.count(insns_[x].bci)) continue;  // dead code
        if (!insn(insns_[x], why)) return false;
        if (nest_ != 0) { why = "unbalanced code" + at(insns_[x].bci); return false; }
      }
    }
    u8(op::end);
    cur_ = exc_block_;
    exceptions();
    u8(op::end);  // loop
    u8(op::unreachable);
    u8(op::end);  // block $spill: unwinding, spill_id says what to write
    int m = (int) spills_.size();
    for (int k = 0; k < m; k++) { u8(op::block); u8(op::void_); }
    if (m > 0) {
      get(P_ASYNC); i32c(1); mem(op::i32_store, 2, 4);  // this thread parks with compiled frames
      get(P_FRAME); get(spill_id_); mem(op::i32_store, 2, (uint32_t) m_.layout.resume_kind);
      get(P_FRAME); get(exc_bci_); mem(op::i32_store, 2, (uint32_t) m_.layout.resume_bci);
      get(spill_id_);
      u8(op::br_table);
      body_.u32((uint32_t) site_spill_.size());
      for (int k : site_spill_) body_.u32((uint32_t) k);
      body_.u32((uint32_t) (m - 1));
    }
    for (int k = 0; k < m; k++) {
      u8(op::end);
      spill_locals(spills_[k].first);
      const std::vector<char>& st = spills_[k].second;
      for (size_t x = 0; x < st.size(); x++) if (st[x] != 'A') { addr_stack(st, (int) x); get(slot((int) x, st[x])); mem(store_op(st[x]), 2, 0); }
      i64c(0); u8(op::return_);
    }
    u8(op::unreachable);
    u8(op::end);  // function
    return true;
  }

  // An exception is pending at exc_bci: this method's handler for it, or out.
  void exceptions() {
    std::set<int> hs;
    for (const Handler& h : m_.handlers) if (block_of_.count(h.handler)) hs.insert(h.handler);
    if (hs.empty()) { i64c(0); u8(op::return_); return; }
    get(P_FRAME); get(exc_bci_); call(m_.handler); set(r_);
    unwound(R_HANDLER, 0, {}, {}, 0, {}, true);  // the locals are in the frame already (exc)
    get(r_); i32c(0); u8(op::i32_lt_s); open_if(); i64c(0); u8(op::return_); close();
    for (int h : hs) { get(r_); i32c(h); u8(op::i32_eq); open_if(); to_block(block_of_.at(h)); close(); }
    u8(op::unreachable);
  }

  bool insn(const Insn& i, std::string& why) {
    const St& pre = pre_.at(i.bci);
    locals_now_ = &pre.locals;
    const std::vector<char>& s = pre.stack;
    St after = pre;
    if (!effect(i, after, why)) return false;
    const std::vector<char>& p = after.stack;
    int d = (int) s.size();
    uint8_t o = i.op;
    auto un = [&](uint8_t w) { read(s, d - 1); u8(w); write(p, d - 1); };
    auto bin = [&](uint8_t w) { read(s, d - 2); read(s, d - 1); u8(w); write(p, d - 2); };
    auto shift64 = [&](uint8_t w) { read(s, d - 2); read(s, d - 1); u8(op::i64_extend_i32_u); u8(w); write(p, d - 2); };
    auto branch = [&](int target) { open_if(); jump(target, i.bci, p); close(); };
    switch (o) {
      case NOP: return true;
      case ACONST_NULL: i32c(0); write(p, d); return true;
      case LCONST_0: case LCONST_1: i64c(o - LCONST_0); write(p, d); return true;
      case DCONST_0: case DCONST_1: u8(op::f64_const); body_.f64(o - DCONST_0); write(p, d); return true;
      case BIPUSH: case SIPUSH: i32c(i.a); write(p, d); return true;
      case LDC: case LDC_W: case LDC2_W: {
        char k; int64_t v;
        m_.constant(i.bci, k, v);
        if (k == 'A') { if (!in_place(i, pre, p)) helper(i, pre, p, 0); return true; }
        if (k == 'I') i32c((int32_t) v);
        else if (k == 'J') i64c(v);
        else if (k == 'F') { uint32_t b = (uint32_t) v; float f; memcpy(&f, &b, 4); u8(op::f32_const); body_.f32(f); }
        else { double f; memcpy(&f, &v, 8); u8(op::f64_const); body_.f64(f); }
        write(p, d);
        return true;
      }
      case ILOAD: case LLOAD: case FLOAD: case DLOAD: get(local(i.a, p[d])); write(p, d); return true;
      case ALOAD: if (pure_) { get(local(i.a, 'A')); write(p, d); return true; } addr_local(i.a, 'A'); mem(op::i32_load, 2, 0); write(p, d); return true;
      case ISTORE: case LSTORE: case FSTORE: case DSTORE: read(s, d - 1); set(local(i.a, s[d - 1])); return true;
      case ASTORE: if (pure_) { read(s, d - 1); set(local(i.a, 'A')); return true; } read(s, d - 1); set(tw_); addr_local(i.a, 'A'); get(tw_); mem(op::i32_store, 2, 0); return true;
      case IINC: get(local(i.a, 'I')); i32c(i.b); u8(op::i32_add); set(local(i.a, 'I')); return true;
      case POP: case POP2: case DUP: case DUP_X1: case DUP_X2: case DUP2: case DUP2_X1: case DUP2_X2: case SWAP: {
        Shuffle sh;
        shuffle(i, s, sh, why);
        for (int j = 0; j < sh.k; j++) { read(s, d - sh.k + j); set(tmp(j, s[d - sh.k + j])); }
        for (size_t m = 0; m < sh.out.size(); m++) { get(tmp(sh.out[m], s[d - sh.k + sh.out[m]])); write(p, d - sh.k + (int) m); }
        return true;
      }
      case IADD: bin(op::i32_add); return true;
      case ISUB: bin(op::i32_sub); return true;
      case IMUL: bin(op::i32_mul); return true;
      case IAND: bin(op::i32_and); return true;
      case IOR: bin(op::i32_or); return true;
      case IXOR: bin(op::i32_xor); return true;
      case ISHL: bin(op::i32_shl); return true;
      case ISHR: bin(op::i32_shr_s); return true;
      case IUSHR: bin(op::i32_shr_u); return true;
      case LADD: bin(op::i64_add); return true;
      case LSUB: bin(op::i64_sub); return true;
      case LMUL: bin(op::i64_mul); return true;
      case LAND: bin(op::i64_and); return true;
      case LOR: bin(op::i64_or); return true;
      case LXOR: bin(op::i64_xor); return true;
      case LSHL: shift64(op::i64_shl); return true;
      case LSHR: shift64(op::i64_shr_s); return true;
      case LUSHR: shift64(op::i64_shr_u); return true;
      case FADD: bin(op::f32_add); return true;
      case FSUB: bin(op::f32_sub); return true;
      case FMUL: bin(op::f32_mul); return true;
      case FDIV: bin(op::f32_div); return true;
      case DADD: bin(op::f64_add); return true;
      case DSUB: bin(op::f64_sub); return true;
      case DMUL: bin(op::f64_mul); return true;
      case DDIV: bin(op::f64_div); return true;
      case FREM:  // fmod is exact, so the double's result is the float's
        read(s, d - 2); u8(op::f64_promote_f32); read(s, d - 1); u8(op::f64_promote_f32); call(m_.fmod); u8(op::f32_demote_f64);
        write(p, d - 2);
        return true;
      case DREM: read(s, d - 2); read(s, d - 1); call(m_.fmod); write(p, d - 2); return true;
      case INEG: i32c(0); read(s, d - 1); u8(op::i32_sub); write(p, d - 1); return true;
      case LNEG: i64c(0); read(s, d - 1); u8(op::i64_sub); write(p, d - 1); return true;
      case FNEG: un(op::f32_neg); return true;
      case DNEG: un(op::f64_neg); return true;
      case IDIV: case IREM: case LDIV: case LREM: {
        bool wide = o == LDIV || o == LREM, div = o == IDIV || o == LDIV;
        // Division by zero throws; MIN / -1 is MIN (wasm traps), MIN % -1 is 0.
        read(s, d - 1); u8(wide ? op::i64_eqz : op::i32_eqz);
        open_if(); throw_(i.bci, 2, [&] { i32c(wide); }, [&] { i32c(0); }, s); close();
        read(s, d - 1);
        if (wide) i64c(-1); else i32c(-1);
        u8(wide ? op::i64_eq : op::i32_eq);
        u8(op::if_); u8(wide ? I64 : I32);
        if (wide) i64c(0); else i32c(0);
        if (div) { read(s, d - 2); u8(wide ? op::i64_sub : op::i32_sub); }
        u8(op::else_);
        read(s, d - 2); read(s, d - 1);
        u8(div ? (wide ? op::i64_div_s : op::i32_div_s) : (wide ? op::i64_rem_s : op::i32_rem_s));
        u8(op::end);
        write(p, d - 2);
        return true;
      }
      case I2L: un(op::i64_extend_i32_s); return true;
      case I2F: un(op::f32_convert_i32_s); return true;
      case I2D: un(op::f64_convert_i32_s); return true;
      case L2I: un(op::i32_wrap_i64); return true;
      case L2F: un(op::f32_convert_i64_s); return true;
      case L2D: un(op::f64_convert_i64_s); return true;
      case F2D: un(op::f64_promote_f32); return true;
      case D2F: un(op::f32_demote_f64); return true;
      case F2I: read(s, d - 1); sat(op::i32_trunc_sat_f32_s); write(p, d - 1); return true;
      case F2L: read(s, d - 1); sat(op::i64_trunc_sat_f32_s); write(p, d - 1); return true;
      case D2I: read(s, d - 1); sat(op::i32_trunc_sat_f64_s); write(p, d - 1); return true;
      case D2L: read(s, d - 1); sat(op::i64_trunc_sat_f64_s); write(p, d - 1); return true;
      case I2B: un(op::i32_extend8_s); return true;
      case I2S: un(op::i32_extend16_s); return true;
      case I2C: read(s, d - 1); i32c(0xffff); u8(op::i32_and); write(p, d - 1); return true;
      case LCMP:
        read(s, d - 2); read(s, d - 1); u8(op::i64_gt_s);
        read(s, d - 2); read(s, d - 1); u8(op::i64_lt_s);
        u8(op::i32_sub); write(p, d - 2);
        return true;
      case FCMPL: case DCMPL: {  // (a > b) - !(a >= b): NaN gives -1
        bool f = o == FCMPL;
        read(s, d - 2); read(s, d - 1); u8(f ? op::f32_gt : op::f64_gt);
        read(s, d - 2); read(s, d - 1); u8(f ? op::f32_ge : op::f64_ge); u8(op::i32_eqz);
        u8(op::i32_sub); write(p, d - 2);
        return true;
      }
      case FCMPG: case DCMPG: {  // !(a <= b) - (a < b): NaN gives 1
        bool f = o == FCMPG;
        read(s, d - 2); read(s, d - 1); u8(f ? op::f32_le : op::f64_le); u8(op::i32_eqz);
        read(s, d - 2); read(s, d - 1); u8(f ? op::f32_lt : op::f64_lt);
        u8(op::i32_sub); write(p, d - 2);
        return true;
      }
      case IF_ACMPEQ: case IF_ACMPNE:
        read(s, d - 2); read(s, d - 1); u8(o == IF_ACMPEQ ? op::i32_eq : op::i32_ne); branch(i.b);
        return true;
      case IFNULL: read(s, d - 1); u8(op::i32_eqz); branch(i.b); return true;
      case IFNONNULL: read(s, d - 1); i32c(0); u8(op::i32_ne); branch(i.b); return true;
      case GOTO: jump(i.b, i.bci, p); return true;
      case TABLESWITCH: case LOOKUPSWITCH:
        read(s, d - 1); set(ti_);
        for (auto& c : i.cases) { get(ti_); i32c(c.first); u8(op::i32_eq); branch(c.second); }
        jump(i.a, i.bci, p);
        return true;
      case IRETURN: read(s, d - 1); u8(op::i64_extend_i32_s); u8(op::return_); return true;
      case LRETURN: read(s, d - 1); u8(op::return_); return true;
      case FRETURN: read(s, d - 1); u8(op::i32_reinterpret_f32); u8(op::i64_extend_i32_u); u8(op::return_); return true;
      case DRETURN: read(s, d - 1); u8(op::i64_reinterpret_f64); u8(op::return_); return true;
      case ARETURN: read(s, d - 1); u8(op::i64_extend_i32_u); u8(op::return_); return true;
      case RETURN: i64c(0); u8(op::return_); return true;
      case ARRAYLENGTH:
        read(s, d - 1); set(ta_);
        null_check(i.bci, ta_, s);
        get(ta_); mem(op::i32_load, 2, (uint32_t) m_.layout.array_length); write(p, d - 1);
        return true;
      case IALOAD: element(i.bci, s, d - 2, d - 1, 2); mem(op::i32_load, 2, m_.layout.base_i); write(p, d - 2); return true;
      case LALOAD: element(i.bci, s, d - 2, d - 1, 3); mem(op::i64_load, 3, m_.layout.base_j); write(p, d - 2); return true;
      case FALOAD: element(i.bci, s, d - 2, d - 1, 2); mem(op::f32_load, 2, m_.layout.base_f); write(p, d - 2); return true;
      case DALOAD: element(i.bci, s, d - 2, d - 1, 3); mem(op::f64_load, 3, m_.layout.base_d); write(p, d - 2); return true;
      case AALOAD: element(i.bci, s, d - 2, d - 1, 2); mem(op::i32_load, 2, m_.layout.base_a); write(p, d - 2); return true;
      case BALOAD: element(i.bci, s, d - 2, d - 1, 0); mem(op::i32_load8_s, 0, m_.layout.base_b); write(p, d - 2); return true;
      case CALOAD: element(i.bci, s, d - 2, d - 1, 1); mem(op::i32_load16_u, 1, m_.layout.base_c); write(p, d - 2); return true;
      case SALOAD: element(i.bci, s, d - 2, d - 1, 1); mem(op::i32_load16_s, 1, m_.layout.base_s); write(p, d - 2); return true;
      case IASTORE: element(i.bci, s, d - 3, d - 2, 2); read(s, d - 1); mem(op::i32_store, 2, m_.layout.base_i); return true;
      case LASTORE: element(i.bci, s, d - 3, d - 2, 3); read(s, d - 1); mem(op::i64_store, 3, m_.layout.base_j); return true;
      case FASTORE: element(i.bci, s, d - 3, d - 2, 2); read(s, d - 1); mem(op::f32_store, 2, m_.layout.base_f); return true;
      case DASTORE: element(i.bci, s, d - 3, d - 2, 3); read(s, d - 1); mem(op::f64_store, 3, m_.layout.base_d); return true;
      case CASTORE: element(i.bci, s, d - 3, d - 2, 1); read(s, d - 1); mem(op::i32_store16, 1, m_.layout.base_c); return true;
      case SASTORE: element(i.bci, s, d - 3, d - 2, 1); read(s, d - 1); mem(op::i32_store16, 1, m_.layout.base_s); return true;
      case BASTORE:  // a boolean[] keeps the low bit, as the interpreter's bastore
        if (m_.layout.klass < 0) { why = "bastore without the klass offset" + at(i.bci); return false; }
        element(i.bci, s, d - 3, d - 2, 0);
        read(s, d - 1);
        i32c(1); i32c(-1);
        get(ta_); mem(op::i32_load, 2, (uint32_t) m_.layout.klass); i32c((int32_t) m_.layout.bool_array_klass); u8(op::i32_eq);
        u8(op::select); u8(op::i32_and);
        mem(op::i32_store8, 0, m_.layout.base_b);
        return true;
      case MONITORENTER: monitors_++; helper(i, pre, p, 1); return true;
      case ATHROW: helper(i, pre, p, 1); exc(i.bci); return true;
      case AASTORE: if (!in_place(i, pre, p)) helper(i, pre, p, 3); return true;
      case NEW: if (!in_place(i, pre, p)) helper(i, pre, p, 0); return true;
      case CHECKCAST: case INSTANCEOF: if (!in_place(i, pre, p)) helper(i, pre, p, 1); return true;
      case NEWARRAY: case ANEWARRAY: case MONITOREXIT: helper(i, pre, p, 1); return true;
      default: break;
    }
    // An instance field, resolved: loaded or stored in place (a reference's store, with its card mark: in_place).
    if (o == GETFIELD && i.foff >= 0) {
      read(s, d - 1); set(ta_);
      null_check(i.bci, ta_, s);
      get(ta_); field_access(i.ft, i.foff, false);
      write(p, d - 1);
      return true;
    }
    if (o == PUTFIELD && i.foff >= 0 && i.ft != 'L' && i.ft != '[') {
      read(s, d - 2); set(ta_);
      null_check(i.bci, ta_, s);
      get(ta_); read(s, d - 1);
      if (i.ft == 'Z') { i32c(1); u8(op::i32_and); }  // as the interpreter stores a boolean
      field_access(i.ft, i.foff, true);
      return true;
    }
    if (is_member(o) && in_place(i, pre, p)) return true;
    if (is_member(o) || o == MULTIANEWARRAY) { helper(i, pre, p, i.pops.size()); return true; }
    if (o >= ICONST_M1 && o <= ICONST_5) { i32c(o - ICONST_M1 - 1); write(p, d); return true; }
    if (o >= FCONST_0 && o <= FCONST_2) { u8(op::f32_const); body_.f32((float) (o - FCONST_0)); write(p, d); return true; }
    if (o >= IFEQ && o <= IF_ICMPLE) {
      static const uint8_t cmp[] = {op::i32_eq, op::i32_ne, op::i32_lt_s, op::i32_ge_s, op::i32_gt_s, op::i32_le_s};
      if (o < IF_ICMPEQ) { read(s, d - 1); i32c(0); u8(cmp[o - IFEQ]); }
      else { read(s, d - 2); read(s, d - 1); u8(cmp[o - IF_ICMPEQ]); }
      branch(i.b);
      return true;
    }
    why = "no code for " + std::to_string(o) + at(i.bci);
    return false;
  }
};

}  // namespace

Translated translate(const MethodIn& m) { return Translator(m).run(); }

}  // namespace wjit
