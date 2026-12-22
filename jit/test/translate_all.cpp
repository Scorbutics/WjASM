// Translates every method of the class files named on stdin (one path a line) as the JIT would in
// HotSpot, each into its own module, and writes them to <out> as [u32 length][module] records for
// validate.mjs to compile. Prints a tally of what it left and why.
//   translate_all <out> < classes.txt
// Built natively (clang++): it checks the translator's output, not HotSpot's side.
#include "../jit_module.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <deque>
#include <map>
#include <string>
#include <vector>

struct Reader {
  std::vector<uint8_t> d;
  size_t p = 0;
  uint8_t u1() { return d.at(p++); }
  uint16_t u2() { uint16_t v = (uint16_t) ((d.at(p) << 8) | d.at(p + 1)); p += 2; return v; }
  uint32_t u4() { uint32_t v = ((uint32_t) u2() << 16); return v | u2(); }
};

struct Cp {
  std::vector<uint8_t> tag;
  std::vector<std::string> utf8;
  std::vector<int64_t> value;
  std::vector<int> a, b;  // the entry's references
  std::string descriptor_of(int i) const {  // a member ref or invokedynamic: its NameAndType's descriptor
    int nat = tag[i] == 18 || tag[i] == 17 ? b[i] : b[i];
    return utf8[b[nat]];
  }
};

struct Ctx { const Cp* cp; const uint8_t* code; };

static int constant(void* c, int bci, char* kind, int64_t* value) {
  Ctx* x = (Ctx*) c;
  const uint8_t* p = x->code + bci;
  int i = p[0] == 18 ? p[1] : (p[1] << 8) | p[2];
  const Cp& cp = *x->cp;
  switch (cp.tag[i]) {
    case 3: *kind = 'I'; break;
    case 4: *kind = 'F'; break;
    case 5: *kind = 'J'; break;
    case 6: *kind = 'D'; break;
    case 7: case 8: case 15: case 16: *kind = 'A'; break;
    case 17: { char k = cp.descriptor_of(i)[0]; if (k != 'L' && k != '[') return 0; *kind = 'A'; break; }
    default: return 0;
  }
  *value = cp.value[i];
  return 1;
}

// Small methods already read, by descriptor: the made-up callees of the calls with that descriptor.
struct Small { Cp cp; std::vector<uint8_t> code; std::string desc; int max_locals; bool is_static; Ctx ctx; };
static std::deque<Small> small;
static std::map<std::string, std::vector<uint32_t>> small_of;  // "s" or "v" and the descriptor -> index + 1
static int small_asked = 0;

// Every getfield / putfield as resolved, at a made-up offset: the inline field code is validated too.
static int field(void* c, int bci, int* offset) {
  (void) c; (void) bci;
  *offset = 16;
  return 1;
}

// Every kind of resolved bytecode, made up, its variants by bci: that code is validated too.
static int resolved(void* c, int bci, WjitInline* out) {
  Ctx* x = (Ctx*) c;
  const uint8_t* p = x->code + bci;
  const Cp& cp = *x->cp;
  auto ref = [&] { return (p[1] << 8) | p[2]; };
  *out = WjitInline{0, 0x1000, 16, (uint32_t) (bci & 1), 0, 0};
  if (bci % 11 == 10) { out->kind = WJIT_COLD; return 1; }
  switch (p[0]) {
    case 18: case 19: out->kind = bci & 1 ? WJIT_ELEMENT : WJIT_MIRROR; return 1;
    case 178: case 179: out->kind = WJIT_STATIC; out->t = cp.descriptor_of(ref())[0]; return 1;
    case 187: out->kind = WJIT_NEW; out->b = bci & 1 ? 8 : 40; return 1;
    case 192: case 193: out->kind = WJIT_CLASS; return 1;
    case 182: case 183: case 184: {
      std::string d = cp.descriptor_of(ref());
      char r = d[d.find(')') + 1];
      if (p[0] != 184) out->a = bci & 1 ? 0x101 : 0x1000;
      out->kind = WJIT_CALL;
      if (d == "()V" && p[0] == 183) out->kind = WJIT_OBJECT_INIT;
      else if (d == "()Ljava/lang/Class;" && p[0] == 182) out->kind = WJIT_GET_CLASS;
      else if (p[0] == 184 && (d == "(F)I" || d == "(I)F" || d == "(D)J" || d == "(J)D")) out->kind = WJIT_BITS;
      else if (d[1] == ')' && r != 'V') { out->kind = p[0] == 184 ? WJIT_STATIC : WJIT_GETTER; out->t = r; }
      if (out->kind == WJIT_CALL) {
        auto it = small_of.find((p[0] == 184 ? "s" : "v") + d);
        if (it != small_of.end()) out->m = it->second[(size_t) bci % it->second.size()];
      }
      return 1;
    }
    default: return 0;
  }
}

static int member(void* c, int bci, char* out, int size) {
  Ctx* x = (Ctx*) c;
  int i = (x->code[bci + 1] << 8) | x->code[bci + 2];
  std::string d = x->cp->descriptor_of(i);
  snprintf(out, (size_t) size, "%s", d.c_str());
  return 1;
}

static int callee(void*, uint32_t m, WjitMethod* out) {
  Small& s = small[m - 1];
  small_asked++;
  out->code = s.code.data(); out->code_length = (int) s.code.size(); out->max_locals = s.max_locals;
  out->is_static = s.is_static; out->descriptor = s.desc.c_str();
  out->constant = constant; out->member = member; out->field = field; out->resolved = resolved;
  out->ctx = &s.ctx;
  return 1;
}

// The targets of the backward branches: where a running loop may enter the code (WjitMethod's osr_bci).
static std::vector<int> loops(const uint8_t* c, int n) {
  std::vector<int> found;
  auto s2 = [&](int at) { return (int) (int16_t) ((c[at] << 8) | c[at + 1]); };
  auto s4 = [&](int at) { return (int) (((uint32_t) c[at] << 24) | (c[at + 1] << 16) | (c[at + 2] << 8) | c[at + 3]); };
  auto length = [](int op) {
    if (op == 16 || op == 18 || (op >= 21 && op <= 25) || (op >= 54 && op <= 58) || op == 169 || op == 188) return 2;
    if (op == 17 || op == 19 || op == 20 || op == 132 || (op >= 153 && op <= 168) || (op >= 178 && op <= 184) || op == 187 ||
        op == 189 || op == 192 || op == 193 || op == 198 || op == 199) return 3;
    return op == 197 ? 4 : op == 185 || op == 186 || op == 200 || op == 201 ? 5 : 1;
  };
  for (int bci = 0; bci < n;) {
    int op = c[bci], l = length(op), to = bci + 1;
    if (op == 0xc4) l = c[bci + 1] == 0x84 ? 6 : 4;
    else if (op == 0xaa || op == 0xab) {
      int p = (bci + 4) & ~3;
      l = op == 0xaa ? p + 12 + 4 * (s4(p + 8) - s4(p + 4) + 1) - bci : p + 8 + 8 * s4(p + 4) - bci;
    } else if ((op >= 0x99 && op <= 0xa7) || op == 0xc6 || op == 0xc7) to = bci + s2(bci + 1);
    else if (op == 0xc8) to = bci + s4(bci + 1);
    if (l <= 0) return {};
    if (to <= bci && to > 0) found.push_back(to);
    bci += l;
  }
  return found;
}

int main(int argc, char** argv) {
  if (argc != 2) { fprintf(stderr, "usage: translate_all <out> < classes.txt\n"); return 2; }
  std::ofstream out(argv[1], std::ios::binary);
  std::map<std::string, int> left;
  int ok = 0, all = 0, osr = 0, bad = 0;
  size_t bytes = 0, osr_bytes = 0;
  char line[4096];
  while (fgets(line, sizeof line, stdin)) {
    line[strcspn(line, "\n")] = 0;
    std::ifstream in(line, std::ios::binary);
    Reader r;
    r.d.assign(std::istreambuf_iterator<char>(in), {});
    if (r.d.size() < 10 || r.u4() != 0xCAFEBABE) continue;
    r.u2(); r.u2();
    int n = r.u2();
    Cp cp;
    cp.tag.assign(n, 0); cp.utf8.assign(n, ""); cp.value.assign(n, 0); cp.a.assign(n, 0); cp.b.assign(n, 0);
    for (int i = 1; i < n; i++) {
      uint8_t t = cp.tag[i] = r.u1();
      switch (t) {
        case 1: { int len = r.u2(); cp.utf8[i].assign((const char*) &r.d[r.p], len); r.p += len; break; }
        case 3: case 4: cp.value[i] = (int32_t) r.u4(); break;
        case 5: case 6: { uint64_t hi = r.u4(); cp.value[i] = (int64_t) ((hi << 32) | r.u4()); i++; break; }
        case 7: case 8: case 16: case 19: case 20: cp.a[i] = r.u2(); break;
        case 9: case 10: case 11: case 12: case 17: case 18: cp.a[i] = r.u2(); cp.b[i] = r.u2(); break;
        case 15: cp.a[i] = r.u1(); cp.b[i] = r.u2(); break;
        default: fprintf(stderr, "%s: constant tag %d\n", line, t); goto next_class;
      }
    }
    {
      r.u2(); r.u2(); r.u2();
      int ni = r.u2(); r.p += 2 * ni;
      int nf = r.u2();
      for (int i = 0; i < nf; i++) { r.u2(); r.u2(); r.u2(); int na = r.u2(); for (int a = 0; a < na; a++) { r.u2(); r.p += r.u4(); } }
      int nm = r.u2();
      for (int i = 0; i < nm; i++) {
        int flags = r.u2();
        std::string desc;
        r.u2();
        desc = cp.utf8[r.u2()];
        int na = r.u2();
        for (int a = 0; a < na; a++) {
          std::string an = cp.utf8[r.u2()];
          uint32_t len = r.u4();
          size_t next = r.p + len;
          if (an == "Code" && !(flags & 0x0020)) {  // not synchronized: HotSpot leaves those to the interpreter
            r.u2();
            WjitMethod m{};
            m.max_locals = r.u2();
            m.code_length = (int) r.u4();
            m.code = &r.d[r.p];
            r.p += m.code_length;
            int nh = r.u2();
            std::vector<int> hs;
            for (int h = 0; h < nh; h++) { hs.push_back(r.u2()); hs.push_back(r.u2()); hs.push_back(r.u2()); r.u2(); }
            m.descriptor = desc.c_str();
            m.is_static = (flags & 0x0008) != 0;
            Ctx ctx{&cp, m.code};
            m.constant = constant;
            m.member = member;
            m.field = field;
            m.resolved = resolved;
            m.callee = callee;
            m.debug_name = "J some/Class.method";
            m.ctx = &ctx;
            m.handlers = hs.data();
            m.handler_count = nh;
            m.poll_bit = 1;
            m.array_length = 8; m.base_b = m.base_c = m.base_s = m.base_i = m.base_f = m.base_a = 12; m.base_j = m.base_d = 16;
            m.klass = 4; m.bool_array_klass = 0x1234;
            m.resume_kind = 28; m.resume_bci = 32; m.resume_tos = 36;
            m.card_base = 0x2000; m.card_shift = 9; m.element_klass = 80; m.secondary_cache = 24; m.klass_flags = 20;
            m.klass_mirror = 60; m.finalizer_bit = 4; m.mark = 1; m.thread_tlab_top = 200; m.thread_tlab_end = 208;
            int mlen = 0, monitors = 0, nsites = 0;
            int* sites = nullptr;
            char why[300];
            all++;
            uint8_t* w = wjit_compile_module(&m, &mlen, &monitors, &sites, &nsites, why, sizeof why);
            free(sites);
            if (w) {
              ok++;
              bytes += mlen;
              uint32_t l = (uint32_t) mlen;
              out.write((const char*) &l, 4);
              out.write((const char*) w, mlen);
              free(w);
              if (m.code_length <= 48 && nh == 0) {
                small.push_back({cp, {m.code, m.code + m.code_length}, desc, m.max_locals, m.is_static != 0, {}});
                Small& s = small.back();
                s.ctx = {&s.cp, s.code.data()};
                std::vector<uint32_t>& v = small_of[(s.is_static ? "s" : "v") + desc];
                if (v.size() < 40) v.push_back((uint32_t) small.size()); else small.pop_back();
              }
              // And entered at one of its loops, not the same in every method; those bytes are not in the tally.
              std::vector<int> at = loops(m.code, m.code_length);
              if (!at.empty()) {
                m.osr_bci = at[(size_t) all % at.size()];
                if ((w = wjit_compile_module(&m, &mlen, &monitors, &sites, &nsites, why, sizeof why)) != nullptr) {
                  osr++;
                  osr_bytes += mlen;
                  l = (uint32_t) mlen;
                  out.write((const char*) &l, 4);
                  out.write((const char*) w, mlen);
                  free(w);
                  free(sites);
                } else {
                  printf("no code entered at a loop: %s\n", why);
                  bad = 1;
                }
              }
            } else {
              std::string k = why;
              size_t at = k.find(" at bci");
              left[at == std::string::npos ? k : k.substr(0, at)]++;
            }
          }
          r.p = next;
        }
      }
    }
  next_class:;
  }
  printf("%d of %d methods translated, %zu bytes of wasm; %d callees asked for\n", ok, all, bytes, small_asked);
  if (osr) printf("%d again with an entry at a loop: %zu bytes\n", osr, osr_bytes);
  for (auto& [why, count] : left) printf("  left %6d: %s\n", count, why.c_str());
  return bad;
}
