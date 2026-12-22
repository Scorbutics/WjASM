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
  *out = WjitInline{0, 0x1000, 16, (uint32_t) (bci & 1), 0, 0, bci % 3 == 0 ? 7u : 0u};
  if (bci % 11 == 10) { out->kind = WJIT_COLD; return 1; }
  switch (p[0]) {
    case 18: case 19: out->kind = bci & 1 ? WJIT_ELEMENT : WJIT_MIRROR; return 1;
    case 178: case 179: out->kind = WJIT_STATIC; out->t = cp.descriptor_of(ref())[0]; return 1;
    case 187: out->kind = WJIT_NEW; out->b = bci & 1 ? 8 : 40; return 1;
    case 192: case 193: out->kind = WJIT_CLASS; return 1;
    case 185: out->kind = WJIT_INTERFACE; return 1;
    case 186: out->kind = WJIT_ADAPTER; out->c = bci & 1 ? 0x1000 : 0; return 1;
    case 182: case 183: case 184: {
      std::string d = cp.descriptor_of(ref());
      char r = d[d.find(')') + 1];
      if (p[0] != 184) out->a = bci & 1 ? 0x101 : 0x1000;
      out->kind = WJIT_CALL;
      if (d == "()V" && p[0] == 183) out->kind = WJIT_OBJECT_INIT;
      else if (d == "()Ljava/lang/Class;" && p[0] == 182) out->kind = WJIT_GET_CLASS;
      else if (p[0] == 184 && (d == "(F)I" || d == "(I)F" || d == "(D)J" || d == "(J)D")) out->kind = WJIT_BITS;
      else if (d[1] == ')' && r != 'V') { out->kind = p[0] == 184 ? WJIT_STATIC : WJIT_GETTER; out->t = r; }
      if (out->kind == WJIT_CALL && bci % 13 == 0 && d.find(";)") != std::string::npos) {
        out->kind = WJIT_LINK; out->b = p[0] == 184 ? (bci & 1 ? WJIT_LINK_DIRECT : WJIT_LINK_VIRTUAL) : WJIT_INVOKE_BASIC;
      }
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

// Direct calls (WjitCalls), unless JIT_DIRECT=0: the offsets are made up, but apart.
static WjitCalls direct_calls(const char* desc, bool is_static) {
  WjitCalls c{};
  c.a_parked = 8;
  const char* off = getenv("JIT_DIRECT");
  if (off != nullptr && strcmp(off, "0") == 0) return c;
  int words = is_static ? 0 : 1;
  for (const char* p = desc + 1; *p != ')'; p++) {
    words += *p == 'J' || *p == 'D' ? 2 : 1;
    while (*p == '[') p++;
    if (*p == 'L') p = strchr(p, ';');
  }
  c.on = 1; c.method = 0x1000; c.cache = 0x1100; c.mirror = 0x1200; c.code = 0x1300; c.entry = 0x1400;
  c.param_words = words; c.stack_words = 8; c.extra_size = 8; c.istate_size = 68; c.frame_at = 36; c.monitor_size = 8; c.o_obj = 4;
  if (const char* compact = getenv("JIT_COMPACT")) c.compact = atoi(compact);
  c.f_stack = 4; c.f_max_locals = 20; c.f_fn = 44;
  int at = 0;
  for (int* p : {&c.i_locals, &c.i_method, &c.i_mirror, &c.i_self, &c.i_bcp, &c.i_constants, &c.i_oop_temp, &c.i_monitor_base, &c.i_stack_base,
                 &c.i_stack, &c.i_stack_limit}) { *p = at; at += 4; }
  c.t_top_frame = 400; c.t_stack = 404; c.t_sp = 412; c.m_entry = 48; c.e_fn = 4; c.e_need = 8;
  c.a_how = 4; c.a_parked = 8; c.a_seen = 12; c.a_limit = 16; c.fn_stub = 1; c.fn_npe = 2; c.fn_interface = 3;
  c.interfaces = 0x3000; c.interface_mask = 4095;
  return c;
}

int main(int argc, char** argv) {
  if (argc != 2) { fprintf(stderr, "usage: translate_all <out> < classes.txt\n"); return 2; }
  std::ofstream out(argv[1], std::ios::binary);
  std::map<std::string, int> left;
  int ok = 0, all = 0;
  size_t bytes = 0;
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
          if (an == "Code" && (!(flags & 0x0020) || getenv("JIT_SYNC") == nullptr) && (!(flags & 0x0020) || direct_calls("()V", true).on)) {  // synchronized: with direct calls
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
            m.calls = direct_calls(desc.c_str(), m.is_static != 0);
            m.calls.is_sync = m.calls.on && (flags & 0x0020) != 0;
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
  for (auto& [why, count] : left) printf("  left %6d: %s\n", count, why.c_str());
  return 0;
}
