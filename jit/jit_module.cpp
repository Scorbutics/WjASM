// See jit_module.h.
#include "jit_module.h"
#include "bytecode_jit.hpp"
#include <cstdlib>
#include <cstring>

using namespace wjit;

// The method itself, its callbacks on a copy of w (a callee's WjitMethod is a temporary).
static void method_in(MethodIn& m, const WjitMethod& w) {
  m.code = w.code;
  m.code_length = w.code_length;
  m.max_locals = w.max_locals;
  m.descriptor = w.descriptor;
  m.is_static = w.is_static != 0;
  m.constant = [w](int bci, char& kind, int64_t& value) { return w.constant(w.ctx, bci, &kind, &value) != 0; };
  if (w.field) m.field = [w](int bci, int& offset) { return w.field(w.ctx, bci, &offset) != 0; };
  if (w.resolved) m.resolved = [w](int bci, WjitInline& out) { return w.resolved(w.ctx, bci, &out) != 0; };
  m.member = [w](int bci, std::string& d) {
    char buf[1024];
    if (!w.member(w.ctx, bci, buf, sizeof buf)) return false;
    d = buf;
    return true;
  };
}

extern "C" uint8_t* wjit_compile_module(const WjitMethod* w, int* len, int* monitors, int** sites, int* site_count,
                                        char* why, int why_size) {
  Module mod;
  MethodIn m;
  method_in(m, *w);
  if (w->callee) m.callee = [w, &m](uint32_t id) {
    WjitMethod c;
    memset(&c, 0, sizeof c);
    std::shared_ptr<MethodIn> in;
    if (!w->callee(w->ctx, id, &c)) return in;
    in = std::make_shared<MethodIn>();
    method_in(*in, c);
    in->callee = m.callee;
    in->layout = m.layout;
    in->poll_bit = m.poll_bit;
    in->fmod = m.fmod;  // the only import its code may call
    return in;
  };
  for (int i = 0; i < w->handler_count; i++) m.handlers.push_back({w->handlers[3 * i], w->handlers[3 * i + 1], w->handlers[3 * i + 2]});
  m.layout = {w->array_length, w->base_b, w->base_c, w->base_s, w->base_i, w->base_j, w->base_f, w->base_d, w->base_a,
              w->klass, w->bool_array_klass, w->resume_kind, w->resume_bci, w->resume_tos,
              w->card_base, w->card_shift, w->element_klass, w->secondary_cache, w->klass_flags, w->klass_mirror,
              w->finalizer_bit, w->mark, w->thread_tlab_top, w->thread_tlab_end};
  m.poll_bit = w->poll_bit;
  m.poll = mod.import_func("env", "jit_poll", FuncType{{I32, I32, I32}, {I32}});
  m.op = mod.import_func("env", "jit_op", FuncType{{I32, I32, I32, I32}, {I32}});
  m.throw_ = mod.import_func("env", "jit_throw", FuncType{{I32, I32, I32, I32, I32, I32}, {}});
  m.handler = mod.import_func("env", "jit_handler", FuncType{{I32, I32}, {I32}});
  m.bail = mod.import_func("env", "jit_bail", FuncType{{I32, I32, I32}, {}});
  m.fmod = mod.import_func("env", "jit_fmod", FuncType{{F64, F64}, {F64}});
  m.resume = mod.import_func("env", "jit_resume", FuncType{{I32, I32}, {}});
  m.site_kind = mod.import_func("env", "jit_site_kind", FuncType{{I32}, {I32}});
  // The same imports for every module of a process, so that wjit_merge_modules can join them: only what the mode uses.
  if (!w->calls.on) m.invoke = mod.import_func("env", "jit_invoke_k", FuncType{{I32, I32, I32, I32, I32}, {I32}});
  if (w->calls.compact & WJIT_COMPACT_FRAME) m.frame = mod.import_func("env", "jit_frame", FuncType{{I32, I32, I32, I32}, {I32}});
  if (w->calls.compact & WJIT_COMPACT_VIRTUAL) m.virtual_ = mod.import_func("env", "jit_virtual", FuncType{{I32, I32, I32}, {I64}});
  if (w->calls.compact & WJIT_COMPACT_INTERFACE) m.interface = mod.import_func("env", "jit_interface", FuncType{{I32, I32, I32}, {I64}});
  mod.import_memory("env", "memory", 1, 65536, true);
  m.calls = w->calls;
  if (m.calls.on) {
    mod.import_table("env", "table");
    m.fn_type = mod.type(FuncType{{I32, I32, I32, I32, I32}, {I64}});
  }
  Translated t = translate(m);
  if (!t.ok) {
    if (why_size > 0) { strncpy(why, t.why.c_str(), (size_t) why_size - 1); why[why_size - 1] = 0; }
    return nullptr;
  }
  mod.define(t.type, t.locals, t.body, "f");
  if (w->debug_name) mod.debug_name(w->debug_name);
  std::vector<uint8_t> bytes = mod.finish();
  uint8_t* out = (uint8_t*) malloc(bytes.size());
  if (out == nullptr) return nullptr;
  memcpy(out, bytes.data(), bytes.size());
  *len = (int) bytes.size();
  *monitors = t.monitors;
  *site_count = (int) t.sites.size();
  *sites = (int*) malloc(3 * sizeof(int) * (t.sites.size() + 1));
  for (size_t i = 0; i < t.sites.size(); i++) {
    (*sites)[3 * i] = t.sites[i].kind; (*sites)[3 * i + 1] = t.sites[i].bci; (*sites)[3 * i + 2] = t.sites[i].tos_words;
  }
  return out;
}

// ---------------------------------------------------------------------------------------------

namespace {
struct Span { const uint8_t* p = nullptr; size_t n = 0; };
struct Sections { Span type, import, func, code, name; };

bool read_u32(const uint8_t*& p, const uint8_t* end, uint32_t& v) {
  v = 0;
  for (int shift = 0; shift < 35; shift += 7) {
    if (p >= end) return false;
    uint8_t c = *p++;
    v |= (uint32_t) (c & 0x7f) << shift;
    if (!(c & 0x80)) return true;
  }
  return false;
}

bool read_sections(const uint8_t* p, int len, Sections& s) {
  const uint8_t* end = p + len;
  if (len < 8) return false;
  p += 8;
  while (p < end) {
    uint8_t id = *p++;
    uint32_t n;
    if (!read_u32(p, end, n) || n > (size_t) (end - p)) return false;
    Span sp; sp.p = p; sp.n = n;
    if (id == 1) s.type = sp;
    else if (id == 2) s.import = sp;
    else if (id == 3) s.func = sp;
    else if (id == 10) s.code = sp;
    else if (id == 0) s.name = sp;
    else if (id != 7) return false;
    p += n;
  }
  // One function, one body.
  return s.type.p && s.import.p && s.func.n >= 2 && s.func.p[0] == 1 && s.code.n >= 2 && s.code.p[0] == 1;
}

// The one function's name, as Module::names writes it; empty when there is none.
std::string function_name(const Span& s) {
  static const uint8_t head[] = {4, 'n', 'a', 'm', 'e', 1};
  if (s.p == nullptr || s.n < sizeof head || memcmp(s.p, head, sizeof head) != 0) return "";
  const uint8_t* p = s.p + sizeof head;
  const uint8_t* end = s.p + s.n;
  uint32_t size, count, index, len;
  if (!read_u32(p, end, size) || !read_u32(p, end, count) || count != 1 || !read_u32(p, end, index) ||
      !read_u32(p, end, len) || len > (size_t) (end - p)) return "";
  return std::string((const char*) p, len);
}

bool same(const Span& a, const Span& b) { return a.n == b.n && memcmp(a.p, b.p, a.n) == 0; }

void section(Bytes& out, uint8_t id, const Bytes& s) { out.u8(id); out.sized(s); }
}  // namespace

extern "C" uint8_t* wjit_merge_modules(const uint8_t* const* modules, const int* lens, const int* indices, int count, int* len) {
  if (count <= 0) return nullptr;
  Sections first;
  Bytes funcs, code;
  std::vector<std::pair<uint32_t, std::string>> names;
  size_t total = 0;
  for (int i = 0; i < count; i++) total += (size_t) lens[i];
  code.b.reserve(total);
  funcs.u32((uint32_t) count);
  code.u32((uint32_t) count);
  for (int i = 0; i < count; i++) {
    Sections s;
    if (!read_sections(modules[i], lens[i], s)) return nullptr;
    if (i == 0) first = s;
    else if (!same(s.type, first.type) || !same(s.import, first.import)) return nullptr;
    std::string name = function_name(s.name);
    if (!name.empty()) names.push_back({(uint32_t) i, name});
    funcs.b.insert(funcs.b.end(), s.func.p + 1, s.func.p + s.func.n);
    code.b.insert(code.b.end(), s.code.p + 1, s.code.p + s.code.n);
  }
  // Their imports, and the table. Functions only before it: the defined ones start after those.
  const uint8_t* p = first.import.p;
  const uint8_t* end = p + first.import.n;
  uint32_t imports, defined = 0;
  bool table = false;  // they import it already
  if (!read_u32(p, end, imports)) return nullptr;
  Bytes import;
  const uint8_t* first_import = p;
  for (uint32_t i = 0, n; i < imports; i++) {
    for (int k = 0; k < 2; k++) { if (!read_u32(p, end, n) || n > (size_t) (end - p)) return nullptr; p += n; }
    if (p >= end) return nullptr;
    uint8_t kind = *p++;
    if (kind == 0x00) { defined++; if (!read_u32(p, end, n)) return nullptr; }
    else if (kind == 0x02) {
      if (p >= end) return nullptr;
      uint8_t flags = *p++;
      if (!read_u32(p, end, n) || ((flags & 1) && !read_u32(p, end, n))) return nullptr;
    } else if (kind == 0x01) {
      if (end - p < 2 || p[0] != 0x70 || p[1] != 0x00) return nullptr;
      p += 2;
      if (!read_u32(p, end, n)) return nullptr;
      table = true;
    } else return nullptr;
  }
  import.u32(imports + (table ? 0 : 1));
  import.b.insert(import.b.end(), first_import, end);
  if (!table) { import.name("env"); import.name("table"); import.u8(0x01); import.u8(0x70); import.u8(0x00); import.u32(0); }
  // One element segment for each run of consecutive table indices.
  Bytes elems;
  uint32_t runs = 0;
  for (int i = 0; i < count; i++) runs += i == 0 || indices[i] != indices[i - 1] + 1;
  elems.u32(runs);
  for (int i = 0; i < count;) {
    int j = i + 1;
    while (j < count && indices[j] == indices[j - 1] + 1) j++;
    elems.u8(0x00);
    elems.u8(op::i32_const); elems.s32(indices[i]); elems.u8(op::end);
    elems.u32((uint32_t) (j - i));
    for (; i < j; i++) elems.u32(defined + (uint32_t) i);
  }
  Bytes out, type;
  const uint8_t head[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
  out.b.insert(out.b.end(), head, head + 8);
  type.b.assign(first.type.p, first.type.p + first.type.n);
  section(out, 1, type);
  section(out, 2, import);
  section(out, 3, funcs);
  section(out, 9, elems);
  section(out, 10, code);
  for (auto& f : names) f.first += defined;
  if (!names.empty()) Module::names(out, names);
  uint8_t* r = (uint8_t*) malloc(out.b.size());
  if (r == nullptr) return nullptr;
  memcpy(r, out.b.data(), out.b.size());
  *len = (int) out.b.size();
  return r;
}
