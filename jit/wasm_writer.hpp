// A wasm binary writer: just what the JIT emits (types, imports, functions, exports, code).
// Header-only, no dependencies: it is compiled into HotSpot (cpu/zero) and into the tests (jit/test).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace wjit {

enum ValType : uint8_t { I32 = 0x7f, I64 = 0x7e, F32 = 0x7d, F64 = 0x7c };

struct Bytes {
  std::vector<uint8_t> b;
  void u8(uint8_t v) { b.push_back(v); }
  void u32(uint32_t v) { do { uint8_t c = v & 0x7f; v >>= 7; if (v) c |= 0x80; b.push_back(c); } while (v); }
  void s32(int32_t v) { s64(v); }
  void s64(int64_t v) {
    for (;;) {
      uint8_t c = v & 0x7f; v >>= 7;  // arithmetic shift
      bool done = (v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40));
      if (!done) c |= 0x80;
      b.push_back(c);
      if (done) return;
    }
  }
  void f32(float v) { const uint8_t* p = reinterpret_cast<const uint8_t*>(&v); b.insert(b.end(), p, p + 4); }
  void f64(double v) { const uint8_t* p = reinterpret_cast<const uint8_t*>(&v); b.insert(b.end(), p, p + 8); }
  void name(const std::string& s) { u32((uint32_t) s.size()); b.insert(b.end(), s.begin(), s.end()); }
  void bytes(const Bytes& o) { b.insert(b.end(), o.b.begin(), o.b.end()); }
  void sized(const Bytes& o) { u32((uint32_t) o.b.size()); bytes(o); }
};

struct FuncType {
  std::vector<ValType> params, results;
  bool operator==(const FuncType& o) const { return params == o.params && results == o.results; }
};

// One module: imported functions first (their indices come first), then defined ones.
class Module {
 public:
  uint32_t type(const FuncType& t) {
    for (uint32_t i = 0; i < types_.size(); i++) if (types_[i] == t) return i;
    types_.push_back(t);
    return (uint32_t) types_.size() - 1;
  }
  // The program's memory (shared under pthreads): code in frame form reads the interpreter's frame.
  void import_memory(const std::string& mod, const std::string& name, uint32_t min_pages, uint32_t max_pages, bool shared) {
    memory_ = {mod, name, min_pages, max_pages, shared, true};
  }
  // The program's function table, the thread's own, for calls between compiled methods.
  void import_table(const std::string& mod, const std::string& name) { table_ = {mod, name, 0, 0, false, true}; }
  uint32_t import_func(const std::string& mod, const std::string& name, const FuncType& t) {
    imports_.push_back({mod, name, type(t)});
    return (uint32_t) imports_.size() - 1;
  }
  // Index the next defined function will have (imports must all be declared before).
  uint32_t next_func() const { return (uint32_t) (imports_.size() + funcs_.size()); }
  uint32_t define(const FuncType& t, const std::vector<ValType>& locals, const Bytes& body, const std::string& export_as) {
    funcs_.push_back({type(t), locals, body, export_as});
    return (uint32_t) (imports_.size() + funcs_.size() - 1);
  }
  std::vector<uint8_t> finish() const {
    Bytes out;
    const uint8_t head[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    out.b.insert(out.b.end(), head, head + 8);
    Bytes s;
    s.u32((uint32_t) types_.size());
    for (const auto& t : types_) {
      s.u8(0x60);
      s.u32((uint32_t) t.params.size()); for (auto v : t.params) s.u8(v);
      s.u32((uint32_t) t.results.size()); for (auto v : t.results) s.u8(v);
    }
    section(out, 1, s);
    if (!imports_.empty() || memory_.used || table_.used) {
      s = Bytes();
      s.u32((uint32_t) imports_.size() + (memory_.used ? 1 : 0) + (table_.used ? 1 : 0));
      for (const auto& i : imports_) { s.name(i.mod); s.name(i.name); s.u8(0x00); s.u32(i.type); }
      if (memory_.used) {
        s.name(memory_.mod); s.name(memory_.name); s.u8(0x02);
        s.u8(memory_.shared ? 0x03 : 0x01); s.u32(memory_.min); s.u32(memory_.max);
      }
      if (table_.used) { s.name(table_.mod); s.name(table_.name); s.u8(0x01); s.u8(0x70); s.u8(0x00); s.u32(0); }  // funcref, from 0
      section(out, 2, s);
    }
    s = Bytes();
    s.u32((uint32_t) funcs_.size());
    for (const auto& f : funcs_) s.u32(f.type);
    section(out, 3, s);
    s = Bytes();
    uint32_t n = 0;
    for (const auto& f : funcs_) n += !f.export_as.empty();
    s.u32(n);
    for (uint32_t i = 0; i < funcs_.size(); i++) {
      if (funcs_[i].export_as.empty()) continue;
      s.name(funcs_[i].export_as); s.u8(0x00); s.u32((uint32_t) imports_.size() + i);
    }
    section(out, 7, s);
    s = Bytes();
    s.u32((uint32_t) funcs_.size());
    for (const auto& f : funcs_) {
      Bytes body;
      // Locals, run-length encoded by type.
      std::vector<std::pair<uint32_t, ValType>> runs;
      for (auto v : f.locals) {
        if (!runs.empty() && runs.back().second == v) runs.back().first++;
        else runs.push_back({1, v});
      }
      body.u32((uint32_t) runs.size());
      for (auto& r : runs) { body.u32(r.first); body.u8(r.second); }
      body.bytes(f.body);
      s.sized(body);
    }
    section(out, 10, s);
    if (!debug_name_.empty() && !funcs_.empty()) names(out, {{(uint32_t) imports_.size(), debug_name_}});
    return out.b;
  }

  // The first defined function's name in profiles and stack traces.
  void debug_name(const std::string& n) { debug_name_ = n; }
  // The "name" section: functions (index, name), by index.
  static void names(Bytes& out, const std::vector<std::pair<uint32_t, std::string>>& fns) {
    Bytes map, s;
    map.u32((uint32_t) fns.size());
    for (const auto& f : fns) { map.u32(f.first); map.name(f.second); }
    s.name("name"); s.u8(0x01); s.sized(map);
    section(out, 0, s);
  }

 private:
  std::string debug_name_;
  struct Import { std::string mod, name; uint32_t type; };
  struct Memory { std::string mod, name; uint32_t min = 0, max = 0; bool shared = false, used = false; } memory_, table_;
  struct Func { uint32_t type; std::vector<ValType> locals; Bytes body; std::string export_as; };
  static void section(Bytes& out, uint8_t id, const Bytes& s) { out.u8(id); out.sized(s); }
  std::vector<FuncType> types_;
  std::vector<Import> imports_;
  std::vector<Func> funcs_;
};

// Opcodes used by the JIT.
namespace op {
constexpr uint8_t unreachable = 0x00, block = 0x02, loop = 0x03, if_ = 0x04, else_ = 0x05, end = 0x0b, br = 0x0c,
  br_if = 0x0d, br_table = 0x0e, return_ = 0x0f, call = 0x10, call_indirect = 0x11, drop = 0x1a, select = 0x1b,
  local_get = 0x20, local_set = 0x21, local_tee = 0x22,
  i32_load = 0x28, i64_load = 0x29, f32_load = 0x2a, f64_load = 0x2b, i32_load8_s = 0x2c, i32_load8_u = 0x2d,
  i32_load16_s = 0x2e, i32_load16_u = 0x2f, i32_store = 0x36, i64_store = 0x37, f32_store = 0x38, f64_store = 0x39,
  i32_store8 = 0x3a, i32_store16 = 0x3b,
  i32_const = 0x41, i64_const = 0x42, f32_const = 0x43, f64_const = 0x44,
  i32_eqz = 0x45, i32_eq = 0x46, i32_ne = 0x47, i32_lt_s = 0x48, i32_lt_u = 0x49, i32_gt_s = 0x4a, i32_gt_u = 0x4b, i32_le_s = 0x4c, i32_le_u = 0x4d, i32_ge_s = 0x4e,
  i32_ge_u = 0x4f,
  i64_eqz = 0x50, i64_eq = 0x51, i64_ne = 0x52, i64_lt_s = 0x53, i64_gt_s = 0x55, i64_ge_s = 0x59,
  f32_eq = 0x5b, f32_ne = 0x5c, f32_lt = 0x5d, f32_gt = 0x5e, f32_le = 0x5f, f32_ge = 0x60,
  f64_eq = 0x61, f64_ne = 0x62, f64_lt = 0x63, f64_gt = 0x64, f64_le = 0x65, f64_ge = 0x66,
  i32_add = 0x6a, i32_sub = 0x6b, i32_mul = 0x6c, i32_div_s = 0x6d, i32_rem_s = 0x6f, i32_and = 0x71, i32_or = 0x72,
  i32_xor = 0x73, i32_shl = 0x74, i32_shr_s = 0x75, i32_shr_u = 0x76, i32_rotl = 0x77,
  i32_clz = 0x67, i32_ctz = 0x68, i32_popcnt = 0x69, i64_clz = 0x79, i64_ctz = 0x7a, i64_popcnt = 0x7b,
  i64_add = 0x7c, i64_sub = 0x7d, i64_mul = 0x7e, i64_div_s = 0x7f, i64_rem_s = 0x81, i64_and = 0x83, i64_or = 0x84,
  i64_xor = 0x85, i64_shl = 0x86, i64_shr_s = 0x87, i64_shr_u = 0x88, i64_rotl = 0x89,
  f32_abs = 0x8b, f32_min = 0x96, f32_max = 0x97,
  f64_abs = 0x99, f64_ceil = 0x9b, f64_floor = 0x9c, f64_nearest = 0x9e, f64_sqrt = 0x9f, f64_min = 0xa4, f64_max = 0xa5,
  f32_neg = 0x8c, f32_add = 0x92, f32_sub = 0x93, f32_mul = 0x94, f32_div = 0x95,
  f64_neg = 0x9a, f64_add = 0xa0, f64_sub = 0xa1, f64_mul = 0xa2, f64_div = 0xa3,
  i32_wrap_i64 = 0xa7, i64_extend_i32_s = 0xac, i64_extend_i32_u = 0xad,
  f32_convert_i32_s = 0xb2, f32_convert_i64_s = 0xb4, f32_demote_f64 = 0xb6, f64_convert_i32_s = 0xb7,
  f64_convert_i64_s = 0xb9, f64_promote_f32 = 0xbb, i32_reinterpret_f32 = 0xbc, i64_reinterpret_f64 = 0xbd,
  f32_reinterpret_i32 = 0xbe, f64_reinterpret_i64 = 0xbf,
  i32_extend8_s = 0xc0, i32_extend16_s = 0xc1;
constexpr uint8_t void_ = 0x40;
// 0xfc-prefixed: the saturating truncations, which are Java's f2i, d2i, f2l, d2l (NaN gives 0).
constexpr uint8_t prefix_fc = 0xfc;
constexpr uint32_t memory_fill = 11;
constexpr uint32_t i32_trunc_sat_f32_s = 0, i32_trunc_sat_f64_s = 2, i64_trunc_sat_f32_s = 4, i64_trunc_sat_f64_s = 6;
// 0xfe-prefixed: atomics, all sequentially consistent. For each kind the forms for (int, long, byte, short), the
// last two zero-extended: rmw_ops + form.
constexpr uint8_t prefix_fe = 0xfe;
constexpr uint32_t atomic_fence = 0x03, atomic_load = 0x10, atomic_store = 0x17, atomic_add = 0x1e, atomic_xchg = 0x41, atomic_cmpxchg = 0x48;
}  // namespace op

}  // namespace wjit
