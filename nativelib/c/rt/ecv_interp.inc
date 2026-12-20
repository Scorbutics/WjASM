// Option C: the instructions the lifter has no translation for, interpreted. The lifted code calls
// __ecv_warning(pc) for each, with every guest register in State; the word is read from the loaded image.
//   ecv_interp(st, w, false)  runs the instruction word; false if it is not one of these
//   ecv_interp(nullptr, w, true)  only says whether it would (interp_check.cpp, for translate.py)
// Families are implemented whole, from the Arm manual's pseudocode. nativelib/c/conform compares them with arm64.
// FPCR's modes are not followed (rounding is to nearest), nor is FPSR updated, as in the lifted code.
namespace interp {

typedef unsigned __int128 u128;
struct Vec {
  uint8_t b[16];
};
static uint32_t bits(uint32_t w, int hi, int lo) { return w >> lo & ((1u << (hi - lo + 1)) - 1); }
static uint64_t mask(int n) { return n >= 64 ? ~0ULL : (1ULL << n) - 1; }
static int64_t sext(uint64_t v, int n) { return n >= 64 ? (int64_t) v : (int64_t) (v << (64 - n)) >> (64 - n); }
// Lane i of size 1 << s bytes.
static uint64_t ug(const Vec &v, int s, int i) {
  uint64_t r = 0;
  memcpy(&r, v.b + (i << s), 1 << s);
  return r;
}
static int64_t sg(const Vec &v, int s, int i) { return sext(ug(v, s, i), 8 << s); }
static uint64_t g(const Vec &v, int s, int i, bool u) { return u ? ug(v, s, i) : (uint64_t) sg(v, s, i); }
static void pt(Vec &v, int s, int i, uint64_t x) { memcpy(v.b + (i << s), &x, 1 << s); }

static uint64_t sat(__int128 v, int n, bool u) {
  __int128 lo = u ? 0 : -((__int128) 1 << (n - 1)), hi = u ? ((__int128) 1 << n) - 1 : ((__int128) 1 << (n - 1)) - 1;
  return (uint64_t) (v < lo ? lo : v > hi ? hi : v) & mask(n);
}
static __int128 wide(uint64_t v, bool u) { return u ? (__int128) v : (__int128) (int64_t) v; }
// A shift by a signed amount (left if positive), rounding and saturating as asked. v is extended already.
static uint64_t shift(uint64_t v, int sh, int n, bool u, bool round, bool satur) {
  __int128 x = wide(v, u);
  if (sh >= 0) {
    if (sh >= n) {
      if (satur) return x == 0 ? 0 : sat(x > 0 ? (__int128) 1 << 100 : -((__int128) 1 << 100), n, u);
      return 0;
    }
    x = (__int128) ((u128) x << sh);
  } else {
    sh = std::min(-sh, n + 1);
    if (round) x += (__int128) 1 << (sh - 1);
    x >>= sh;
  }
  return satur ? sat(x, n, u) : (uint64_t) x & mask(n);
}

// ---- floating point: the host's arithmetic, arm64's NaNs ----

template <typename F>
struct Fp;
template <>
struct Fp<float> {
  typedef uint32_t U;
  static const U quiet = 1u << 22, nan = 0x7fc00000;
};
template <>
struct Fp<double> {
  typedef uint64_t U;
  static const U quiet = 1ULL << 51, nan = 0x7ff8000000000000ULL;
};
template <typename F>
static F from(uint64_t v) {
  typename Fp<F>::U u = (typename Fp<F>::U) v;
  F f;
  memcpy(&f, &u, sizeof f);
  return f;
}
template <typename F>
static uint64_t raw(F f) {
  typename Fp<F>::U u;
  memcpy(&u, &f, sizeof f);
  return u;
}
template <typename F>
static bool is_nan(uint64_t v) { return (v & (mask(8 * sizeof(F)) >> 1)) > (Fp<F>::nan & ~(uint64_t) Fp<F>::quiet); }
template <typename F>
static bool snan(uint64_t v) { return is_nan<F>(v) && !(v & Fp<F>::quiet); }
template <typename F>
static uint64_t pick_nan(std::initializer_list<uint64_t> v) {  // signalling ones first
  for (uint64_t x : v)
    if (snan<F>(x)) return x | Fp<F>::quiet;
  for (uint64_t x : v)
    if (is_nan<F>(x)) return x;
  return 0;
}
template <typename F>
static uint64_t made(F r) { return r != r ? (uint64_t) Fp<F>::nan : raw(r); }
enum Op2 { MUL, DIV, ADD, SUB, MAX, MIN, MAXNM, MINNM, NMUL, MULX, ABD, RECPS, RSQRTS };
template <typename F>
static uint64_t fp2(Op2 op, uint64_t x, uint64_t y) {
  const uint64_t sign = 1ULL << (8 * sizeof(F) - 1);
  if (op == RECPS || op == RSQRTS) x ^= sign;
  if ((op == MAXNM || op == MINNM) && is_nan<F>(x) != is_nan<F>(y) && !snan<F>(x) && !snan<F>(y)) return is_nan<F>(x) ? y : x;
  if (uint64_t n = pick_nan<F>({x, y})) return op == NMUL ? n ^ sign : op == ABD ? n & ~sign : n;
  F a = from<F>(x), b = from<F>(y);
  switch (op) {
    case MUL: return made<F>(a * b);
    case NMUL: return made<F>(a * b) ^ sign;
    case DIV: return made<F>(a / b);
    case ADD: return made<F>(a + b);
    case SUB: return made<F>(a - b);
    case ABD: return made<F>(a - b) & ~sign;
    case MAX: case MAXNM: return a == b ? x & y : a > b ? x : y;  // +0 over -0
    case MIN: case MINNM: return a == b ? x | y : a < b ? x : y;
    case MULX:
      if ((std::isinf(a) && b == 0) || (a == 0 && std::isinf(b))) return raw<F>(2) | ((x ^ y) & sign);
      return made<F>(a * b);
    case RECPS:
      if ((std::isinf(a) && b == 0) || (a == 0 && std::isinf(b))) return raw<F>(2);
      return made<F>(std::fma(a, b, (F) 2));
    case RSQRTS:
      if ((std::isinf(a) && b == 0) || (a == 0 && std::isinf(b))) return raw<F>((F) 1.5);
      if (std::fabs(a) < std::fabs(b)) std::swap(a, b);  // (half a denormal is not exact)
      return made<F>(std::fma(a / 2, b, (F) 1.5));
  }
  return 0;
}
template <typename F>
static uint64_t fp_fma(uint64_t a, uint64_t n, uint64_t m) {  // a + n * m
  F x = from<F>(n), y = from<F>(m);
  bool inf_zero = (std::isinf(x) && y == 0) || (x == 0 && std::isinf(y));
  if (inf_zero && is_nan<F>(a) && !snan<F>(a)) return Fp<F>::nan;
  if (uint64_t r = pick_nan<F>({a, n, m})) return r;
  return made<F>(std::fma(x, y, from<F>(a)));
}
// mode: n(earest even) p m z a x i
template <typename F>
static F round_to(F v, char mode) {
  switch (mode) {
    case 'p': return std::ceil(v);
    case 'm': return std::floor(v);
    case 'z': return std::trunc(v);
    case 'a': return std::round(v);
    default: {
      F r = std::round(v);
      return std::fabs(r - v) == (F) 0.5 ? 2 * std::round(v / 2) : r;
    }
  }
}
template <typename F>
static uint64_t fp_round(uint64_t v, char mode) {
  if (is_nan<F>(v)) return v | Fp<F>::quiet;
  return raw<F>(std::copysign(round_to(from<F>(v), mode), from<F>(v)));
}
template <typename F>
static uint64_t fp_sqrt(uint64_t v) { return is_nan<F>(v) ? v | Fp<F>::quiet : made<F>(std::sqrt(from<F>(v))); }
template <typename F>
static uint64_t to_int(uint64_t v, int n, bool u, char mode, int fbits) {
  if (is_nan<F>(v)) return 0;
  double d = round_to(std::ldexp((double) from<F>(v), fbits), mode);
  double top = std::ldexp(1.0, u ? n : n - 1);
  if (d >= top) return u ? mask(n) : mask(n - 1);
  if (d < (u ? 0 : -top)) return u ? 0 : 1ULL << (n - 1);
  return (u ? (uint64_t) d : (uint64_t) (int64_t) d) & mask(n);
}
template <typename F>
static uint64_t from_int(uint64_t v, bool u, int fbits) { return raw<F>(std::ldexp(u ? (F) v : (F) (int64_t) v, -fbits)); }
static uint64_t widen(uint64_t v) {
  if (!is_nan<float>(v)) return raw<double>(from<float>(v));
  return (v & 0x80000000) << 32 | 0x7ff8000000000000ULL | (v & 0x3fffff) << 29;
}
static uint64_t narrow(uint64_t v) {
  if (!is_nan<double>(v)) return raw<float>((float) from<double>(v));
  return (v >> 32 & 0x80000000) | 0x7fc00000 | (v >> 29 & 0x3fffff);
}
// FCVTXN: to single, inexact results made odd
static uint64_t narrow_odd(uint64_t v) {
  if (is_nan<double>(v)) return narrow(v);
  double d = from<double>(v);
  float f = (float) d;
  if ((double) f == d) return raw<float>(f);
  uint32_t u = (uint32_t) raw<float>(f);
  if (std::fabs((double) f) > std::fabs(d)) u--;  // towards zero
  return u | 1;
}
// The estimates are exact values given by the architecture. a: 256-511, and 128-511.
static int recip_estimate(int a) { return ((1 << 19) / (a * 2 + 1) + 1) / 2; }
static int rsqrt_estimate(int a) {
  a = a < 256 ? a * 2 + 1 : ((a >> 1 << 1) + 1) * 2;
  int b = 512;
  while ((int64_t) a * (b + 1) * (b + 1) < 1 << 28) b++;
  return (b + 1) / 2;
}
template <typename F>
static uint64_t fp_estimate(uint64_t v, bool root) {
  const int n = 8 * sizeof(F), fb = n == 32 ? 23 : 52, bias3 = n == 32 ? 253 : 2045;
  const uint64_t sign = v & 1ULL << (n - 1), inf = mask(n - 1 - fb) << fb, frac52 = (1ULL << 52) - 1;
  if (is_nan<F>(v)) return v | Fp<F>::quiet;
  const uint64_t mag = v & mask(n - 1);
  if (mag == 0) return sign | inf;
  if (root && sign) return Fp<F>::nan;
  if (mag == inf) return root ? 0 : sign;
  if (!root && mag < 1ULL << (fb - 2)) return sign | inf;
  int64_t exp = (int64_t) (mag >> fb);
  uint64_t f = (mag & mask(fb)) << (52 - fb);
  if (exp == 0) {
    exp = 1;
    while (!(f >> 52)) f <<= 1, exp--;
    f &= frac52;
  }
  int est, scaled;
  if (root) {
    scaled = exp & 1 ? 128 | (int) (f >> 45) : 256 | (int) (f >> 44);
    est = rsqrt_estimate(scaled);
    exp = ((n == 32 ? 380 : 3068) - exp) >> 1;
  } else {
    est = recip_estimate(256 | (int) (f >> 44));
    exp = bias3 - exp;
  }
  f = (uint64_t) (est & 0xff) << 44;
  if (exp == 0) f = 1ULL << 51 | f >> 1;
  else if (exp < 0) f = 1ULL << 50 | f >> 2, exp = 0;
  return (root ? 0 : sign) | (uint64_t) exp << fb | f >> (52 - fb);
}
template <typename F>
static uint64_t fp_recpx(uint64_t v) {
  const int n = 8 * sizeof(F), fb = n == 32 ? 23 : 52;
  if (is_nan<F>(v)) return v | Fp<F>::quiet;
  const uint64_t ones = mask(n - 1 - fb), exp = v >> fb & ones;
  return (v & 1ULL << (n - 1)) | (exp ? ~exp & ones : ones - 1) << fb;
}
#define FP(fn, d, ...) ((d) ? fn<double>(__VA_ARGS__) : fn<float>(__VA_ARGS__))
template <typename F>
static uint64_t fp_cmp(int kind, uint64_t x, uint64_t y) {  // 0 eq 1 ge 2 gt; 3 ge 4 gt of absolute values
  F a = from<F>(x), b = from<F>(y);
  if (kind >= 3) a = std::fabs(a), b = std::fabs(b);
  bool r = kind == 0 ? a == b : kind % 2 == 1 ? a >= b : a > b;
  return r ? ~0ULL : 0;
}

// ---- execution ----

struct Cpu {
  State *st;
  uint64_t x(int i) const { return i == 31 ? 0 : ((Reg *) ((uint8_t *) &st->gpr.x0 + 16 * i))->qword; }
  void setx(int i, uint64_t v) {
    if (i != 31) ((Reg *) ((uint8_t *) &st->gpr.x0 + 16 * i))->qword = v;
  }
  uint64_t base(int i) const { return i == 31 ? st->gpr.sp.qword : x(i); }
  void setbase(int i, uint64_t v) {
    if (i == 31) st->gpr.sp.qword = v;
    else setx(i, v);
  }
  Vec v(int i) const {
    Vec r;
    memcpy(&r, &st->simd.v[i], 16);
    return r;
  }
  void setv(int i, const Vec &r) { memcpy(&st->simd.v[i], &r, 16); }
  void half(int i, Vec r, bool q) {  // a 64-bit result clears the upper half
    if (!q) memset(r.b + 8, 0, 8);
    setv(i, r);
  }
  void scalar(int i, int s, uint64_t x) {
    Vec r = {};
    pt(r, s, 0, x);
    setv(i, r);
  }
  static uint64_t load(uint64_t a, int s) {
    uint64_t r = 0;
    memcpy(&r, (const void *) (uintptr_t) a, 1 << s);
    return r;
  }
  static void save(uint64_t a, int s, uint64_t x) { memcpy((void *) (uintptr_t) a, &x, 1 << s); }
};

// LSE atomics: LDADD, LDCLR, LDEOR, LDSET, LDSMAX, LDSMIN, LDUMAX, LDUMIN, SWP, CAS, CASP (sequentially consistent
// whatever their ordering bits ask: a stronger order is a correct one).
template <typename T>
static T atomic_op(T *p, int op, T v) {
  using S = std::make_signed_t<T>;
  T old = __atomic_load_n(p, __ATOMIC_SEQ_CST), want;
  do {
    switch (op) {
      case 0: want = old + v; break;
      case 1: want = old & ~v; break;
      case 2: want = old ^ v; break;
      case 3: want = old | v; break;
      case 4: want = (S) old > (S) v ? old : v; break;
      case 5: want = (S) old < (S) v ? old : v; break;
      case 6: want = old > v ? old : v; break;
      case 7: want = old < v ? old : v; break;
      default: want = v;  // SWP
    }
  } while (!__atomic_compare_exchange_n(p, &old, want, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
  return old;
}
static bool atomics(Cpu c, uint32_t w, bool dry) {
  const int rt = w & 31, rn = bits(w, 9, 5), rs = bits(w, 20, 16), size = w >> 30;
  if ((w & 0x3F200C00) == 0x38200000) {  // LD<op>, SWP
    const int o3 = w >> 15 & 1, opc = bits(w, 14, 12);
    if (o3 && opc) return false;
    if (dry) return true;
    void *p = (void *) (uintptr_t) c.base(rn);
    const int op = o3 ? 8 : opc;
    const uint64_t v = c.x(rs);
    uint64_t old;
    switch (size) {
      case 0: old = atomic_op((uint8_t *) p, op, (uint8_t) v); break;
      case 1: old = atomic_op((uint16_t *) p, op, (uint16_t) v); break;
      case 2: old = atomic_op((uint32_t *) p, op, (uint32_t) v); break;
      default: old = atomic_op((uint64_t *) p, op, v);
    }
    return c.setx(rt, old), true;
  }
  if ((w & 0x3FA07C00) == 0x08A07C00) {  // CAS: Rs is what is expected, and gets what was there
    if (dry) return true;
    void *p = (void *) (uintptr_t) c.base(rn);
    const uint64_t want = c.x(rt);
    uint64_t old = c.x(rs);
    switch (size) {
      case 0: { uint8_t e = (uint8_t) old; __atomic_compare_exchange_n((uint8_t *) p, &e, (uint8_t) want, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); old = e; break; }
      case 1: { uint16_t e = (uint16_t) old; __atomic_compare_exchange_n((uint16_t *) p, &e, (uint16_t) want, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); old = e; break; }
      case 2: { uint32_t e = (uint32_t) old; __atomic_compare_exchange_n((uint32_t *) p, &e, (uint32_t) want, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); old = e; break; }
      default: __atomic_compare_exchange_n((uint64_t *) p, &old, want, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    return c.setx(rs, old), true;
  }
  if ((w & 0xBFA07C00) == 0x08207C00) {  // CASP: a pair, of W or X registers
    if ((rs & 1) || (rt & 1)) return false;
    if (dry) return true;
    void *p = (void *) (uintptr_t) c.base(rn);
    if (w >> 30 & 1) {  // 16 bytes: no atomic that wide in wasm (nor on every host), so under a lock of CASP's own
      static std::mutex wide;
      std::lock_guard<std::mutex> g(wide);
      uint64_t *q = (uint64_t *) p, e0 = q[0], e1 = q[1];
      if (e0 == c.x(rs) && e1 == c.x(rs + 1)) q[0] = c.x(rt), q[1] = c.x(rt + 1);
      return c.setx(rs, e0), c.setx(rs + 1, e1), true;
    }
    uint64_t e = c.x(rs + 1) << 32 | (uint32_t) c.x(rs), d = c.x(rt + 1) << 32 | (uint32_t) c.x(rt);
    __atomic_compare_exchange_n((uint64_t *) p, &e, d, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return c.setx(rs, (uint32_t) e), c.setx(rs + 1, e >> 32), true;
  }
  return false;
}

static bool loads(Cpu c, uint32_t w, bool dry) {
  int rt = w & 31, rn = bits(w, 9, 5), rm = bits(w, 20, 16);
  bool q = w >> 30 & 1, L = w >> 22 & 1;
  // LD1-4, ST1-4 of whole registers
  bool post = (w & 0xBFA00000) == 0x0C800000;
  if (post || (w & 0xBFBF0000) == 0x0C000000) {
    int op = bits(w, 15, 12), s = bits(w, 11, 10), rpt, selem;
    switch (op) {
      case 0: rpt = 1, selem = 4; break;
      case 2: rpt = 4, selem = 1; break;
      case 4: rpt = 1, selem = 3; break;
      case 6: rpt = 3, selem = 1; break;
      case 7: rpt = 1, selem = 1; break;
      case 8: rpt = 1, selem = 2; break;
      case 10: rpt = 2, selem = 1; break;
      default: return false;
    }
    if (s == 3 && !q && selem != 1) return false;
    if (dry) return true;
    int n = (q ? 16 : 8) >> s;
    uint64_t a = c.base(rn), p = a;
    Vec r[4] = {};
    if (!L)
      for (int i = 0; i < rpt * selem; i++) r[i] = c.v((rt + i) % 32);
    for (int k = 0; k < rpt; k++)
      for (int e = 0; e < n; e++)
        for (int i = 0; i < selem; i++, p += 1 << s) {
          if (L) pt(r[k + i], s, e, Cpu::load(p, s));
          else Cpu::save(p, s, ug(r[k + i], s, e));
        }
    if (L)
      for (int i = 0; i < rpt * selem; i++) c.setv((rt + i) % 32, r[i]);
    if (post) c.setbase(rn, a + (rm == 31 ? p - a : c.x(rm)));
    return true;
  }
  // ... of one lane, or of one element to every lane
  post = (w & 0xBF800000) == 0x0D800000;
  if (post || (w & 0xBF9F0000) == 0x0D000000) {
    int op = bits(w, 15, 13), S = w >> 12 & 1, size = bits(w, 11, 10), s = op >> 1, lane = 0;
    int selem = ((op & 1) << 1 | (w >> 21 & 1)) + 1;
    bool all = false;
    switch (s) {
      case 0: lane = q << 3 | S << 2 | size; break;
      case 1:
        if (size & 1) return false;
        lane = q << 2 | S << 1 | size >> 1;
        break;
      case 2:
        if (size & 2) return false;
        if (size == 0) lane = q << 1 | S;
        else if (S) return false;
        else lane = q, s = 3;
        break;
      default:
        if (!L || S) return false;
        all = true, s = size;
    }
    if (dry) return true;
    uint64_t a = c.base(rn), p = a;
    for (int i = 0; i < selem; i++, p += 1 << s) {
      int t = (rt + i) % 32;
      Vec r = c.v(t);
      if (all) {
        uint64_t x = Cpu::load(p, s);
        for (int e = 0; e < 16 >> s; e++) pt(r, s, e, x);
        c.half(t, r, q);
      } else if (L) {
        pt(r, s, lane, Cpu::load(p, s));
        c.setv(t, r);
      } else {
        Cpu::save(p, s, ug(r, s, lane));
      }
    }
    if (post) c.setbase(rn, a + (rm == 31 ? p - a : c.x(rm)));
    return true;
  }
  // Pairs: no-allocate, post-index, offset, pre-index
  if ((w & 0x3A000000) == 0x28000000) {
    int opc = w >> 30, mode = bits(w, 24, 23), rt2 = bits(w, 14, 10);
    bool simd = w >> 26 & 1, ldpsw = !simd && opc == 1;
    if (opc == 3 || (ldpsw && (!L || mode == 0))) return false;
    int s = simd ? 2 + opc : opc == 2 ? 3 : 2;
    if (dry) return true;
    uint64_t imm = (uint64_t) (sext(bits(w, 21, 15), 7) * (1 << s)), a = c.base(rn), p = mode == 1 ? a : a + imm;
    int t[2] = {rt, rt2};
    uint64_t val[2][2] = {};
    for (int i = 0; i < 2; i++) {
      uint64_t at = p + ((uint64_t) i << s);
      if (L) {
        val[i][0] = Cpu::load(at, std::min(s, 3));
        if (s == 4) val[i][1] = Cpu::load(at + 8, 3);
      } else if (simd) {
        memcpy((void *) (uintptr_t) at, &c.st->simd.v[t[i]], 1 << s);
      } else {
        Cpu::save(at, s, c.x(t[i]));
      }
    }
    for (int i = 0; L && i < 2; i++) {
      if (simd) memcpy(&c.st->simd.v[t[i]], val[i], 16);
      else c.setx(t[i], ldpsw ? (uint64_t) (int32_t) val[i][0] : val[i][0]);
    }
    if (mode == 1 || mode == 3) c.setbase(rn, a + imm);
    return true;
  }
  // LDAR, STLR (and LDLAR, STLLR; whatever the bits that should be one), LDAPR
  if ((w & 0x3FA00000) == 0x08800000 || (w & 0x3FFFFC00) == 0x38BFC000) {
    int s = w >> 30;
    if (dry) return true;
    bool load = (w & 0x20000000) || L;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (load) c.setx(rt, Cpu::load(c.base(rn), s));
    else Cpu::save(c.base(rn), s, c.x(rt));
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return true;
  }
  if ((w & 0xFF000000) == 0xD8000000 || (w & 0xFFC00000) == 0xF9800000 || (w & 0xFFE00C00) == 0xF8800000) return true;  // PRFM
  // One register: [Xn, Xm/Wm, extend], and the immediate forms
  bool reg = (w & 0x3B200C00) == 0x38200800, uimm = (w & 0x3B000000) == 0x39000000, simm = (w & 0x3B200000) == 0x38000000;
  if (reg || uimm || simm) {
    int size = w >> 30, opc = bits(w, 23, 22), option = bits(w, 15, 13), kind = bits(w, 11, 10), s = size;
    bool simd = w >> 26 & 1, store, sx = false;
    if (simd) {
      if (opc & 2) {
        if (size) return false;
        s = 4;
      }
      store = !(opc & 1);
    } else {
      if (size == 3 && opc >= 2) return opc == 2 && reg && (option & 2);  // PRFM
      if (size == 2 && opc == 3) return false;
      store = opc == 0, sx = opc >= 2;
    }
    if (reg && !(option & 2)) return false;
    if (dry) return true;
    uint64_t a = c.base(rn), p = a, off = 0;
    if (reg) {
      uint64_t m = c.x(rm);
      off = option == 2 ? (uint32_t) m : option == 6 ? (uint64_t) (int32_t) m : m;
      p = a + (w >> 12 & 1 ? off << s : off);
    } else if (uimm) {
      p = a + ((uint64_t) bits(w, 21, 10) << s);
    } else {
      off = (uint64_t) sext(bits(w, 20, 12), 9);
      p = kind == 1 ? a : a + off;
    }
    if (simd) {
      u128 t = 0;
      if (store) {
        memcpy((void *) (uintptr_t) p, &c.st->simd.v[rt], 1 << s);
      } else {
        memcpy(&t, (const void *) (uintptr_t) p, 1 << s);
        memcpy(&c.st->simd.v[rt], &t, 16);
      }
    } else if (store) {
      Cpu::save(p, s, c.x(rt));
    } else {
      uint64_t t = Cpu::load(p, s);
      if (sx) t = (uint64_t) sext(t, 8 << s);
      c.setx(rt, opc == 3 ? (uint32_t) t : t);
    }
    if (simm && (kind & 1)) c.setbase(rn, a + off);
    return true;
  }
  return false;
}

static bool scalars(Cpu c, uint32_t w, bool dry) {
  int rd = w & 31, rn = bits(w, 9, 5), rm = bits(w, 20, 16), ra = bits(w, 14, 10);
  if ((w & 0xFFFFF01F) == 0xD503301F) {  // DSB, DMB, ISB
    int op = bits(w, 7, 5);
    if (op < 4 || op > 6) return false;
    if (!dry) std::atomic_thread_fence(std::memory_order_seq_cst);
    return true;
  }
  if ((w & 0xFFFFF0E0) == 0xD50B7020) {  // DC ZVA; DC CVAC, CVAU, CVAP, CVADP, CIVAC and IC IVAU do nothing here
    int crm = bits(w, 11, 8);
    if (crm != 4 && crm != 5 && (crm < 10 || crm > 14)) return false;
    if (!dry && crm == 4) memset((void *) (uintptr_t) (c.x(rd) & ~63ULL), 0, 64);
    return true;
  }
  if ((w & 0xFFFFFFE0) == 0xD53BE040 || (w & 0xFFFFFFE0) == 0xD53BE000) {  // CNTVCT_EL0 in ns, CNTFRQ_EL0
    if (dry) return true;
    struct timespec t = {};
    if (w & 0x40) clock_gettime(CLOCK_MONOTONIC, &t);
    return c.setx(rd, w & 0x40 ? (uint64_t) t.tv_sec * 1000000000 + t.tv_nsec : 1000000000), true;
  }
  if ((w & 0x7F000000) == 0x1B000000) {  // MADD, MSUB, SMADDL, UMADDL, ..., SMULH, UMULH
    bool sf = w >> 31, sub = w >> 15 & 1;
    int op = bits(w, 23, 21);
    if (op != 0 && (!sf || (op != 1 && op != 2 && op != 5 && op != 6) || ((op == 2 || op == 6) && sub))) return false;
    if (dry) return true;
    uint64_t n = c.x(rn), m = c.x(rm), a = c.x(ra), r;
    if (op == 2) r = (uint64_t) ((__int128) (int64_t) n * (int64_t) m >> 64);
    else if (op == 6) r = (uint64_t) ((u128) n * m >> 64);
    else {
      if (op == 1) n = (uint64_t) (int32_t) n, m = (uint64_t) (int32_t) m;
      if (op == 5) n = (uint32_t) n, m = (uint32_t) m;
      r = sub ? a - n * m : a + n * m;
    }
    return c.setx(rd, sf ? r : (uint32_t) r), true;
  }
  if ((w & 0x7FE0E000) == 0x1AC04000) {  // CRC32, CRC32C
    int size = bits(w, 11, 10);
    if ((size == 3) != (w >> 31)) return false;
    if (dry) return true;
    uint32_t crc = (uint32_t) c.x(rn), poly = w >> 12 & 1 ? 0x82F63B78 : 0xEDB88320;
    uint64_t m = c.x(rm);
    for (int i = 0; i < 1 << size; i++) {
      crc ^= m >> (8 * i) & 0xff;
      for (int j = 0; j < 8; j++) crc = crc >> 1 ^ (crc & 1 ? poly : 0);
    }
    return c.setx(rd, crc), true;
  }
  int type = bits(w, 23, 22);
  bool d = type == 1;
  int s = 2 + d;
  uint64_t sign = 1ULL << (8 * (1 << s) - 1);
  if ((w & 0x7F200000) == 0x1E000000) {  // fixed point
    int op = bits(w, 20, 16), fbits = 64 - (int) bits(w, 15, 10);
    bool sf = w >> 31;
    if (type > 1 || (op != 2 && op != 3 && op != 24 && op != 25) || (!sf && fbits > 32)) return false;
    if (dry) return true;
    bool u = op & 1;
    if (op < 24) {
      uint64_t v = sf ? c.x(rn) : u ? (uint32_t) c.x(rn) : (uint64_t) (int32_t) c.x(rn);
      return c.scalar(rd, s, FP(from_int, d, v, u, fbits)), true;
    }
    return c.setx(rd, FP(to_int, d, ug(c.v(rn), s, 0), sf ? 64 : 32, u, 'z', fbits)), true;
  }
  if (type > 1) return false;
  if ((w & 0xFF207C00) == 0x1E204000) {  // one source
    int op = bits(w, 20, 15);
    static const char modes[] = "npmza\0xi";
    if (op > 15 || op == 6 || op == 13 || op == 4 + d) return false;
    if (op == 7) return false;  // to half precision
    if (dry) return true;
    uint64_t v = ug(c.v(rn), s, 0);
    if (op == 4 || op == 5) return c.scalar(rd, op == 5 ? 3 : 2, op == 5 ? widen(v) : narrow(v)), true;
    uint64_t r = op == 0 ? v : op == 1 ? v & ~sign : op == 2 ? v ^ sign : op == 3 ? FP(fp_sqrt, d, v) : FP(fp_round, d, v, modes[op - 8]);
    return c.scalar(rd, s, r), true;
  }
  if ((w & 0xFF200C00) == 0x1E200800) {  // two
    int op = bits(w, 15, 12);
    if (op > 8) return false;
    if (dry) return true;
    return c.scalar(rd, s, FP(fp2, d, (Op2) op, ug(c.v(rn), s, 0), ug(c.v(rm), s, 0))), true;
  }
  if ((w & 0xFF000000) == 0x1F000000) {  // three: FMADD, FMSUB, FNMADD, FNMSUB
    if (dry) return true;
    bool o1 = w >> 21 & 1, o0 = w >> 15 & 1;
    uint64_t n = ug(c.v(rn), s, 0), m = ug(c.v(rm), s, 0), a = ug(c.v(ra), s, 0);
    if (o1) a ^= sign;
    if (o1 != o0) n ^= sign;
    return c.scalar(rd, s, FP(fp_fma, d, a, n, m)), true;
  }
  return false;
}

// Vector arithmetic, and the scalar forms of the same operations (one lane).
static bool vectors(Cpu c, uint32_t w, bool dry) {
  const int rd = w & 31, rn = bits(w, 9, 5), rm = bits(w, 20, 16), size = bits(w, 23, 22);
  const bool u = w >> 29 & 1, one = (w & 0xD0000000) == 0x50000000, q = one || (w >> 30 & 1);
  if (!one && (w & 0x90000000)) return false;
  const uint32_t k = w & 0x0F000000;  // 0E: vectors; 0F: by element or immediate
  const int n = one ? 1 : (q ? 16 : 8) >> size;
  Vec a, b, o, r = {};
  if (!dry) a = c.v(rn), b = c.v(rm), o = c.v(rd);

  if (k == 0x0E000000 && (w & 0x00200400) == 0x00200400) {  // three registers of the same type
    const int op = bits(w, 15, 11);
    if (op < 0x18) {
      if (size == 3 && !q && op != 3) return false;  // (op 3, the logical ones: size picks the operation)
      if (op == 3) {
        if (one) return false;
        if (dry) return true;
        for (int i = 0; i < 2; i++) {
          uint64_t x = ug(a, 3, i), y = ug(b, 3, i), z = ug(o, 3, i);
          uint64_t v = !u ? (size == 0 ? x & y : size == 1 ? x & ~y : size == 2 ? x | y : x | ~y)
                          : (size == 0 ? x ^ y : size == 1 ? y ^ ((y ^ x) & z) : size == 2 ? z ^ ((z ^ x) & y) : z ^ ((z ^ x) & ~y));
          pt(r, 3, i, v);
        }
        return c.half(rd, r, q), true;
      }
      const int e = 8 << size;
      switch (op) {
        case 0: case 2: case 4: case 12: case 13: case 14: case 15: case 18: case 20: case 21:
          if (size == 3 || one) return false;
          break;
        case 19:
          if (one || (u ? size != 0 : size == 3)) return false;
          break;
        case 22:
          if (size == 0 || size == 3) return false;
          break;
        case 23:
          if (u || one) return false;
          break;
        case 6: case 7: case 8: case 10: case 16: case 17:
          if (one && size != 3) return false;
          break;
      }
      if (dry) return true;
      for (int i = 0; i < n; i++) {
        uint64_t x = g(a, size, i, u), y = g(b, size, i, u), z = ug(o, size, i), v = 0;
        int sh = (int8_t) ug(b, size, i);
        bool less = u ? x < y : (int64_t) x < (int64_t) y;
        switch (op) {
          case 0: v = (uint64_t) ((wide(x, u) + wide(y, u)) >> 1); break;
          case 1: v = sat(wide(x, u) + wide(y, u), e, u); break;
          case 2: v = (uint64_t) ((wide(x, u) + wide(y, u) + 1) >> 1); break;
          case 4: v = (uint64_t) ((wide(x, u) - wide(y, u)) >> 1); break;
          case 5: v = sat(wide(x, u) - wide(y, u), e, u); break;
          case 6: v = !less && x != y ? ~0ULL : 0; break;
          case 7: v = !less ? ~0ULL : 0; break;
          case 8: case 9: case 10: case 11: v = shift(x, sh, e, u, op >= 10, op & 1); break;
          case 12: v = less ? y : x; break;
          case 13: v = less ? x : y; break;
          case 14: case 15: v = (less ? y - x : x - y) + (op == 15 ? z : 0); break;
          case 16: v = u ? x - y : x + y; break;
          case 17: v = (u ? x == y : (x & y) != 0) ? ~0ULL : 0; break;
          case 18: v = u ? z - x * y : z + x * y; break;
          case 19:
            if (!u) v = x * y;
            else
              for (int j = 0; j < 8; j++) v ^= y >> j & 1 ? x << j : 0;
            break;
          case 22: v = sat((2 * (__int128) sg(a, size, i) * sg(b, size, i) + (u ? (__int128) 1 << (e - 1) : 0)) >> e, e, false); break;
          case 20: case 21: case 23: {  // pairwise
            const Vec &p = i < n / 2 ? a : b;
            int j = 2 * (i % (n / 2));
            uint64_t l = g(p, size, j, u), h = g(p, size, j + 1, u);
            bool lt = u ? l < h : (int64_t) l < (int64_t) h;
            v = op == 23 ? l + h : (op == 20) == lt ? h : l;
            break;
          }
        }
        pt(r, size, i, v);
      }
      return c.half(rd, r, q), true;
    }
    // floating point
    const bool d = size & 1, hi = size >> 1;
    const int s = 2 + d, m = one ? 1 : (q ? 16 : 8) >> s;
    if (d && !q) return false;
    int cmp = -1, o2 = -1, fused = 0;
    bool pair = false;
    switch (op << 1 | u) {
      case 0x18 << 1: o2 = hi ? MINNM : MAXNM; break;
      case 0x18 << 1 | 1: o2 = hi ? MINNM : MAXNM, pair = true; break;
      case 0x19 << 1: fused = hi ? -1 : 1; break;
      case 0x1A << 1: o2 = hi ? SUB : ADD; break;
      case 0x1A << 1 | 1: o2 = hi ? ABD : ADD, pair = !hi; break;
      case 0x1B << 1: o2 = hi ? -1 : MULX; break;
      case 0x1B << 1 | 1: o2 = hi ? -1 : MUL; break;
      case 0x1C << 1: cmp = hi ? -1 : 0; break;
      case 0x1C << 1 | 1: cmp = hi ? 2 : 1; break;
      case 0x1D << 1 | 1: cmp = hi ? 4 : 3; break;
      case 0x1E << 1: o2 = hi ? MIN : MAX; break;
      case 0x1E << 1 | 1: o2 = hi ? MIN : MAX, pair = true; break;
      case 0x1F << 1: o2 = hi ? RSQRTS : RECPS; break;
      case 0x1F << 1 | 1: o2 = hi ? -1 : DIV; break;
    }
    if (cmp < 0 && o2 < 0 && !fused) return false;
    if (one && !(cmp >= 0 || o2 == MULX || o2 == RECPS || o2 == RSQRTS || o2 == ABD)) return false;
    if (dry) return true;
    for (int i = 0; i < m; i++) {
      uint64_t x = ug(a, s, i), y = ug(b, s, i);
      if (pair) {
        const Vec &p = i < m / 2 ? a : b;
        x = ug(p, s, 2 * (i % (m / 2))), y = ug(p, s, 2 * (i % (m / 2)) + 1);
      }
      uint64_t v = cmp >= 0 ? FP(fp_cmp, d, cmp, x, y)
                   : fused  ? FP(fp_fma, d, ug(o, s, i), fused < 0 ? x ^ (1ULL << ((8 << s) - 1)) : x, y)
                            : FP(fp2, d, (Op2) o2, x, y);
      pt(r, s, i, v);
    }
    return c.half(rd, r, q), true;
  }

  if (k == 0x0E000000 && (w & 0x003E0C00) == 0x00200800) {  // two registers
    const int op = bits(w, 16, 12), e = 8 << size;
    const bool d = size & 1, hi = size >> 1;
    const int s = 2 + d, m = one ? 1 : (q ? 16 : 8) >> s;
    if (op <= 0x0B) {
      if (size == 3 && !q) return false;
      if (one && !(op == 3 || op == 7 || (op >= 8 && size == 3))) return false;
      switch (op) {
        case 0: if (size > (u ? 1 : 2)) return false; break;
        case 1: if (u || size) return false; break;
        case 2: case 6: case 4: if (size == 3) return false; break;
        case 5: if (size > (int) u) return false; break;
        case 10: if (u) return false; break;
      }
      if (dry) return true;
      if (op <= 1) {  // the elements of each 64, 32 or 16-bit block, reversed
        int block = (op == 1 ? 2 : u ? 4 : 8) >> size;
        for (int i = 0; i < n; i++) pt(r, size, i, ug(a, size, i ^ (block - 1)));
        return c.half(rd, r, q), true;
      }
      if (op == 2 || op == 6) {  // add pairs, twice as wide
        for (int i = 0; i < n / 2; i++)
          pt(r, size + 1, i, g(a, size, 2 * i, u) + g(a, size, 2 * i + 1, u) + (op == 6 ? ug(o, size + 1, i) : 0));
        return c.half(rd, r, q), true;
      }
      if (op == 5) {
        for (int i = 0; i < 16; i++) {
          uint8_t x = a.b[i], v = 0;
          if (!u) v = (uint8_t) __builtin_popcount(x);
          else if (!size) v = (uint8_t) ~x;
          else
            for (int j = 0; j < 8; j++) v |= (x >> j & 1) << (7 - j);
          r.b[i] = v;
        }
        return c.half(rd, r, q), true;
      }
      for (int i = 0; i < n; i++) {
        int64_t x = sg(a, size, i);
        uint64_t ux = ug(a, size, i), v = 0;
        switch (op) {
          case 3: v = u ? sat(wide(ug(o, size, i), true) + x, e, true) : sat((__int128) sg(o, size, i) + wide(ux, true), e, false); break;
          case 4: {
            uint64_t y = u ? ux : (ux ^ (uint64_t) (x >> 63 & 1 ? ~0ULL : 0)) & mask(e);
            v = (y ? __builtin_clzll(y) - (64 - e) : e) - !u;
            break;
          }
          case 7: v = sat(u || x < 0 ? -(__int128) x : x, e, false); break;
          case 8: v = (u ? x >= 0 : x > 0) ? ~0ULL : 0; break;
          case 9: v = (u ? x <= 0 : x == 0) ? ~0ULL : 0; break;
          case 10: v = x < 0 ? ~0ULL : 0; break;
          case 11: v = u || x < 0 ? -(uint64_t) x : (uint64_t) x; break;
        }
        pt(r, size, i, v);
      }
      return c.half(rd, r, q), true;
    }
    if (op == 0x12 || op == 0x14 || op == 0x13) {
      if (size == 3 || (one && (op == 0x13 || (op == 0x12 && !u))) || (op == 0x13 && !u)) return false;
      if (dry) return true;
      const int cnt = one ? 1 : 8 >> size, up = !one && (w >> 30 & 1) ? cnt : 0;
      if (op == 0x13) {  // SHLL
        for (int i = 0; i < cnt; i++) pt(r, size + 1, i, ug(a, size, i + up) << e);
        return c.setv(rd, r), true;
      }
      if (up) memcpy(r.b, o.b, 8);
      for (int i = 0; i < cnt; i++) {
        uint64_t x = ug(a, size + 1, i);
        __int128 sx = sg(a, size + 1, i);
        pt(r, size, i + up, op == 0x12 ? (u ? sat(sx, e, true) : x) : u ? sat(wide(x, true), e, true) : sat(sx, e, false));
      }
      return c.setv(rd, r), true;
    }
    if (op == 0x16 || op == 0x17) {  // FCVTN, FCVTL between single and double
      if (hi || !d || (u ? op == 0x17 : one)) return false;
      if (dry) return true;
      if (one) return c.scalar(rd, 2, narrow_odd(ug(a, 3, 0))), true;
      const int up = w >> 30 & 1 ? 2 : 0;
      if (op == 0x17) {
        for (int i = 0; i < 2; i++) pt(r, 3, i, widen(ug(a, 2, i + up)));
      } else {
        if (up) memcpy(r.b, o.b, 8);
        for (int i = 0; i < 2; i++) pt(r, 2, i + up, u ? narrow_odd(ug(a, 3, i)) : narrow(ug(a, 3, i)));
      }
      return c.setv(rd, r), true;
    }
    if (d && !q) return false;
    const uint64_t sign = 1ULL << ((8 << s) - 1);
    char round = 0, conv = 0;
    int zero = -1;
    bool swap = false, ok = false;
    switch (op) {
      case 0x0C: ok = hi, zero = u ? 1 : 2; break;                // FCMGT, FCMGE with 0
      case 0x0D: ok = hi, zero = u ? 1 : 0, swap = u; break;      // FCMEQ, FCMLE
      case 0x0E: ok = hi && !u, zero = 2, swap = true; break;     // FCMLT
      case 0x0F: ok = hi && !one; break;                          // FABS, FNEG
      case 0x18: ok = !one && !(u && hi), round = u ? 'a' : hi ? 'p' : 'n'; break;
      case 0x19: ok = !one, round = u ? (hi ? 'i' : 'x') : hi ? 'z' : 'm'; break;
      case 0x1A: ok = true, conv = hi ? 'p' : 'n'; break;
      case 0x1B: ok = true, conv = hi ? 'z' : 'm'; break;
      case 0x1C: ok = !hi || (!one && !d), conv = hi ? 0 : 'a'; break;  // FCVTA; URECPE, URSQRTE
      case 0x1D: ok = true; break;                                // SCVTF, UCVTF; FRECPE, FRSQRTE
      case 0x1F: ok = hi && u != one; break;                      // FSQRT; FRECPX
    }
    if (!ok) return false;
    if (dry) return true;
    for (int i = 0; i < m; i++) {
      uint64_t x = ug(a, s, i), v;
      if (zero >= 0) v = swap ? FP(fp_cmp, d, zero, 0, x) : FP(fp_cmp, d, zero, x, 0);
      else if (op == 0x0F) v = u ? x ^ sign : x & ~sign;
      else if (round) v = FP(fp_round, d, x, round);
      else if (conv) v = FP(to_int, d, x, 8 << s, u, conv, 0);
      else if (op == 0x1C) {
        bool low = u ? !(x >> 30) : !(x >> 31);
        v = low ? 0xffffffff : (uint64_t) (u ? rsqrt_estimate((int) (x >> 23)) : recip_estimate((int) (x >> 23))) << 23;
      } else if (op == 0x1D && hi) v = FP(fp_estimate, d, x, u);
      else if (op == 0x1F && one) v = FP(fp_recpx, d, x);
      else if (op == 0x1D) v = FP(from_int, d, g(a, s, i, u), u, 0);
      else v = FP(fp_sqrt, d, x);
      pt(r, s, i, v);
    }
    return c.half(rd, r, q), true;
  }

  if (k == 0x0E000000 && u && (w & 0x003E0C00) == 0x00300800) {  // FMAXV, FMINV..., and scalar FMAXP, FADDP...
    const int op = bits(w, 16, 12), s = 2 + (size & 1);
    const bool hi = size >> 1, d = s == 3;
    if (!(op == 0x0C || op == 0x0F || (op == 0x0D && one && !hi)) || (!one && (d || !q))) return false;
    if (dry) return true;
    const Op2 o2 = op == 0x0D ? ADD : op == 0x0C ? (hi ? MINNM : MAXNM) : hi ? MIN : MAX;
    uint64_t v = FP(fp2, d, o2, ug(a, s, 0), ug(a, s, 1));
    if (!one) v = fp2<float>(o2, v, fp2<float>(o2, ug(a, s, 2), ug(a, s, 3)));
    return c.scalar(rd, s, v), true;
  }

  if (k == 0x0E000000 && (w & 0x00208400) == 0x00008400) {  // SQRDMLAH, SQRDMLSH, SDOT, UDOT
    const int op = bits(w, 14, 11), e = 8 << size;
    if (op == 2 && !one && size == 2) {
      if (dry) return true;
      for (int i = 0; i < n; i++) {
        uint64_t v = ug(o, 2, i);
        for (int j = 0; j < 4; j++) v += g(a, 0, 4 * i + j, u) * g(b, 0, 4 * i + j, u);
        pt(r, 2, i, v);
      }
      return c.half(rd, r, q), true;
    }
    if (op > 1 || !u || size == 0 || size == 3) return false;
    if (dry) return true;
    for (int i = 0; i < n; i++) {
      __int128 p = 2 * (__int128) sg(a, size, i) * sg(b, size, i);
      pt(r, size, i, sat(((__int128) sg(o, size, i) * ((__int128) 1 << e) + (op ? -p : p) + ((__int128) 1 << (e - 1))) >> e, e, false));
    }
    return c.half(rd, r, q), true;
  }

  if (k == 0x0E000000 && (w & 0x00200C00) == 0x00200000) {  // three registers, long and narrow
    const int op = bits(w, 15, 12), e = 8 << size, cnt = one ? 1 : 8 >> size, up = q && !one ? cnt : 0;
    if (one && op != 9 && op != 11 && op != 13) return false;
    if (op == 14) {  // PMULL
      if (u || (size != 0 && size != 3)) return false;
      if (dry) return true;
      if (size == 0) {
        for (int i = 0; i < 8; i++) {
          uint64_t v = 0;
          for (int j = 0; j < 8; j++) v ^= ug(b, 0, i + up) >> j & 1 ? ug(a, 0, i + up) << j : 0;
          pt(r, 1, i, v);
        }
      } else {
        uint64_t x = ug(a, 3, q), y = ug(b, 3, q);
        u128 v = 0;
        for (int j = 0; j < 64; j++)
          if (y >> j & 1) v ^= (u128) x << j;
        memcpy(&r, &v, 16);
      }
      return c.setv(rd, r), true;
    }
    if (size == 3 || op == 15) return false;
    if ((op == 9 || op == 11 || op == 13) && (u || size == 0)) return false;
    if (dry) return true;
    if (op == 4 || op == 6) {  // the high halves of the sums; rounded if U
      if (up) memcpy(r.b, o.b, 8);
      for (int i = 0; i < cnt; i++) {
        uint64_t x = ug(a, size + 1, i), y = ug(b, size + 1, i);
        pt(r, size, i + up, ((op == 4 ? x + y : x - y) + (u ? 1ULL << (e - 1) : 0)) >> e);
      }
      return c.setv(rd, r), true;
    }
    for (int i = 0; i < cnt; i++) {
      uint64_t x = op == 1 || op == 3 ? ug(a, size + 1, i) : g(a, size, i + up, u), y = g(b, size, i + up, u), z = ug(o, size + 1, i), v = 0;
      uint64_t diff = (u ? x < y : (int64_t) x < (int64_t) y) ? y - x : x - y;
      switch (op) {
        case 0: case 1: v = x + y; break;
        case 2: case 3: v = x - y; break;
        case 5: v = z + diff; break;
        case 7: v = diff; break;
        case 8: v = z + x * y; break;
        case 10: v = z - x * y; break;
        case 12: v = x * y; break;
        default: {
          __int128 p = (__int128) (int64_t) sat(2 * (__int128) (int64_t) x * (int64_t) y, 2 * e, false);
          p = sext((uint64_t) p, 2 * e);
          v = op == 13 ? (uint64_t) p : sat((__int128) sext(z, 2 * e) + (op == 9 ? p : -p), 2 * e, false);
        }
      }
      pt(r, size + 1, i, v);
    }
    return c.setv(rd, r), true;
  }

  if (k == 0x0E000000 && !one && !u && (w & 0x00208C00) == 0x00000800) {  // UZP, TRN, ZIP
    const int op = bits(w, 14, 12);
    if (op == 0 || op == 4 || (size == 3 && !q)) return false;
    if (dry) return true;
    const int part = op >> 2, h = n / 2;
    for (int i = 0; i < n; i++) {
      uint64_t v;
      if ((op & 3) == 1) v = i < h ? ug(a, size, 2 * i + part) : ug(b, size, 2 * (i - h) + part);
      else if ((op & 3) == 2) v = ug(i & 1 ? b : a, size, (i & ~1) + part);
      else v = ug(i & 1 ? b : a, size, i / 2 + part * h);
      pt(r, size, i, v);
    }
    return c.half(rd, r, q), true;
  }

  if (k == 0x0F000000 && !(w & 0x400)) {  // by element
    const int op = bits(w, 15, 12), H = w >> 11 & 1, L = w >> 21 & 1, M = w >> 20 & 1;
    if (op == 1 || op == 5 || op == 9) {  // FMLA, FMLS, FMUL, FMULX
      if (size < 2 || (u && op != 9)) return false;
      const bool d = size & 1;
      if (d && (L || !q)) return false;
      if (dry) return true;
      const int s = 2 + d, m = one ? 1 : (q ? 16 : 8) >> s;
      const uint64_t y = ug(c.v(rm), s, d ? H : H << 1 | L), sign = 1ULL << ((8 << s) - 1);
      for (int i = 0; i < m; i++) {
        uint64_t x = ug(a, s, i);
        pt(r, s, i, op == 9 ? FP(fp2, d, u ? MULX : MUL, x, y) : FP(fp_fma, d, ug(o, s, i), op == 5 ? x ^ sign : x, y));
      }
      return c.half(rd, r, q), true;
    }
    if (op == 14 && size == 2 && !one) {  // SDOT, UDOT
      if (dry) return true;
      const Vec el = c.v(rm);
      for (int i = 0; i < n; i++) {
        uint64_t v = ug(o, 2, i);
        for (int j = 0; j < 4; j++) v += g(a, 0, 4 * i + j, u) * g(el, 0, 4 * (H << 1 | L) + j, u);
        pt(r, 2, i, v);
      }
      return c.half(rd, r, q), true;
    }
    if (size == 0 || size == 3) return false;
    const bool rdm = u && (op == 13 || op == 15);  // SQRDMLAH, SQRDMLSH
    const bool lng = op == 2 || op == 6 || op == 10 || op == 3 || op == 7 || op == 11, dbl = lng && (op & 1);
    if (!lng && !((op == 0 && u) || (op == 4 && u) || (op == 8 && !u) || ((op == 12 || op == 13) && !u) || rdm)) return false;
    if ((dbl && u) || (one && !dbl && op != 12 && op != 13 && !rdm)) return false;
    if (dry) return true;
    const int e = 8 << size, reg = size == 1 ? rm & 15 : rm, lane = size == 1 ? H << 2 | L << 1 | M : H << 1 | L;
    const Vec el = c.v(reg);
    const uint64_t y = g(el, size, lane, u && lng);
    const int cnt = one ? 1 : lng ? 8 >> size : n, up = lng && !one && (w >> 30 & 1) ? cnt : 0;
    for (int i = 0; i < cnt; i++) {
      uint64_t x = g(a, size, i + up, u && lng), z = ug(o, lng ? size + 1 : size, i), v;
      if (dbl) {
        __int128 p = sext(sat(2 * (__int128) (int64_t) x * (int64_t) y, 2 * e, false), 2 * e);
        v = op == 11 ? (uint64_t) p : sat((__int128) sext(z, 2 * e) + (op == 3 ? p : -p), 2 * e, false);
      } else if (rdm) {
        __int128 p = 2 * (__int128) (int64_t) x * (int64_t) y;
        v = sat(((__int128) sext(z, e) * ((__int128) 1 << e) + (op == 15 ? -p : p) + ((__int128) 1 << (e - 1))) >> e, e, false);
      } else if (op >= 12) {
        v = sat((2 * (__int128) (int64_t) x * (int64_t) y + (op == 13 ? (__int128) 1 << (e - 1) : 0)) >> e, e, false);
      } else {
        v = op == 0 || op == 2 ? z + x * y : op == 4 || op == 6 ? z - x * y : x * y;
      }
      pt(r, lng ? size + 1 : size, i, v);
    }
    if (lng) return c.setv(rd, r), true;
    return c.half(rd, r, q), true;
  }

  if (k == 0x0F000000 && !(w & 0x00800000) && bits(w, 22, 19)) {  // shifts by an immediate
    const int immh = bits(w, 22, 19), imm = bits(w, 22, 16), op = bits(w, 15, 11), s = 31 - __builtin_clz(immh), e = 8 << s;
    const int right = 2 * e - imm, left = imm - e;
    const int cnt = one ? 1 : (q ? 16 : 8) >> s;
    if (op >= 0x10 && op <= 0x14) {
      if (s == 3 || (one && (op == 0x14 || (op <= 0x11 && !u)))) return false;
      if (dry) return true;
      const int h = one ? 1 : 8 >> s, up = !one && (w >> 30 & 1) ? h : 0;
      if (op == 0x14) {  // SSHLL, USHLL
        for (int i = 0; i < h; i++) pt(r, s + 1, i, g(a, s, i + up, u) << left);
        return c.setv(rd, r), true;
      }
      if (up) memcpy(r.b, o.b, 8);
      for (int i = 0; i < h; i++) {
        bool from_u = op >= 0x12 && u;
        __int128 x = wide(g(a, s + 1, i, from_u), from_u);
        if (op & 1) x += (__int128) 1 << (right - 1);
        x >>= right;
        pt(r, s, i + up, op >= 0x12 ? sat(x, e, u) : u ? sat(x, e, true) : (uint64_t) x);
      }
      return c.setv(rd, r), true;
    }
    if (s == 3 && !q) return false;
    if (op == 0x1C || op == 0x1F) {  // fixed point
      if (s < 2) return false;
      if (dry) return true;
      const bool d = s == 3;
      for (int i = 0; i < cnt; i++)
        pt(r, s, i, op == 0x1C ? FP(from_int, d, g(a, s, i, u), u, right) : FP(to_int, d, ug(a, s, i), e, u, 'z', right));
      return c.half(rd, r, q), true;
    }
    if (!(op == 0 || op == 2 || op == 4 || op == 6 || (op == 8 && u) || op == 10 || (op == 12 && u) || op == 14)) return false;
    if (one && s != 3 && op < 12) return false;
    if (dry) return true;
    for (int i = 0; i < cnt; i++) {
      uint64_t x = g(a, s, i, u), z = ug(o, s, i), v;
      if (op <= 6) v = shift(x, -right, e, u, op >= 4, false) + (op & 2 ? z : 0);
      else if (op == 8) v = right == e ? z : (z & ~(mask(e) >> right)) | ug(a, s, i) >> right;
      else if (op == 10) v = ug(a, s, i) << left | (u ? z & mask(left) : 0);
      else if (op == 12) v = sat((__int128) sg(a, s, i) * ((__int128) 1 << left), e, true);
      else v = shift(x, left, e, u, false, true);
      pt(r, s, i, v);
    }
    return c.half(rd, r, q), true;
  }

  if (!one && (w & 0x9FF80400) == 0x0F000400) {  // MOVI, MVNI, ORR, BIC, FMOV of an immediate
    const int cm = bits(w, 15, 12);
    const uint64_t i8 = bits(w, 18, 16) << 5 | bits(w, 9, 5);
    if ((w & 0x800) || (cm == 15 && u && !q)) return false;
    if (dry) return true;
    uint64_t v;
    bool merge = cm < 12 && (cm & 1);
    if (cm < 8) v = (i8 << (8 * (cm >> 1))) * 0x100000001ULL;
    else if (cm < 12) v = (i8 << (8 * (cm >> 1 & 1))) * 0x0001000100010001ULL;
    else if (cm < 14) v = (cm & 1 ? i8 << 16 | 0xffff : i8 << 8 | 0xff) * 0x100000001ULL;
    else if (cm == 14 && !u) v = i8 * 0x0101010101010101ULL;
    else if (cm == 14) {
      v = 0;
      for (int j = 0; j < 8; j++) v |= i8 >> j & 1 ? 0xffULL << (8 * j) : 0;
    } else if (!u) {
      v = ((i8 & 0x80) << 24 | (i8 & 0x40 ? 0x3e000000 : 0x40000000) | (i8 & 0x3f) << 19) * 0x100000001ULL;
    } else {
      v = (i8 & 0x80) << 56 | (i8 & 0x40 ? 0x3fc0000000000000ULL : 0x4000000000000000ULL) | (i8 & 0x3f) << 48;
    }
    for (int i = 0; i < 2; i++) pt(r, 3, i, merge ? (u ? ug(o, 3, i) & ~v : ug(o, 3, i) | v) : u && cm < 14 ? ~v : v);
    return c.half(rd, r, q), true;
  }
  return false;
}

static uint64_t ror(uint64_t v, int n) { return n ? v >> n | v << (64 - n) : v; }
static bool hashes(Cpu c, uint32_t w, bool dry) {  // SHA-3 and SHA-512
  const int rd = w & 31, rn = bits(w, 9, 5), rm = bits(w, 20, 16), ra = bits(w, 14, 10);
  int op;
  if ((w & 0xFFE08000) == 0xCE000000) op = 0;       // EOR3
  else if ((w & 0xFFE08000) == 0xCE200000) op = 1;  // BCAX
  else if ((w & 0xFFE00000) == 0xCE800000) op = 2;  // XAR
  else if ((w & 0xFFE0FC00) == 0xCE608C00) op = 3;  // RAX1
  else if ((w & 0xFFE0FC00) == 0xCE608000) op = 4;  // SHA512H
  else if ((w & 0xFFE0FC00) == 0xCE608400) op = 5;  // SHA512H2
  else if ((w & 0xFFE0FC00) == 0xCE608800) op = 6;  // SHA512SU1
  else if ((w & 0xFFFFFC00) == 0xCEC08000) op = 7;  // SHA512SU0
  else return false;
  if (dry) return true;
  Vec n = c.v(rn), m = c.v(rm), a = c.v(ra), d = c.v(rd), r = {};
  auto S1 = [](uint64_t v) { return ror(v, 14) ^ ror(v, 18) ^ ror(v, 41); };
  auto S0 = [](uint64_t v) { return ror(v, 28) ^ ror(v, 34) ^ ror(v, 39); };
  uint64_t n0 = ug(n, 3, 0), n1 = ug(n, 3, 1), m0 = ug(m, 3, 0), m1 = ug(m, 3, 1), d0 = ug(d, 3, 0), d1 = ug(d, 3, 1), v0, v1;
  switch (op) {
    case 0: v0 = n0 ^ m0 ^ ug(a, 3, 0), v1 = n1 ^ m1 ^ ug(a, 3, 1); break;
    case 1: v0 = n0 ^ (m0 & ~ug(a, 3, 0)), v1 = n1 ^ (m1 & ~ug(a, 3, 1)); break;
    case 2: v0 = ror(n0 ^ m0, bits(w, 15, 10)), v1 = ror(n1 ^ m1, bits(w, 15, 10)); break;
    case 3: v0 = n0 ^ ror(m0, 63), v1 = n1 ^ ror(m1, 63); break;
    case 4:
      v1 = ((m1 & n0) ^ (~m1 & n1)) + S1(m1) + d1;
      v0 = v1 + m0;
      v0 = ((v0 & m1) ^ (~v0 & n0)) + S1(v0) + d0;
      break;
    case 5:
      v1 = ((n0 & m1) ^ (n0 & m0) ^ (m1 & m0)) + S0(m0) + d1;
      v0 = ((v1 & m0) ^ (v1 & m1) ^ (m1 & m0)) + S0(v1) + d0;
      break;
    case 6:
      v0 = d0 + m0 + (ror(n0, 19) ^ ror(n0, 61) ^ (n0 >> 6));
      v1 = d1 + m1 + (ror(n1, 19) ^ ror(n1, 61) ^ (n1 >> 6));
      break;
    default:
      v0 = d0 + (ror(d1, 1) ^ ror(d1, 8) ^ (d1 >> 7));
      v1 = d1 + (ror(n0, 1) ^ ror(n0, 8) ^ (n0 >> 7));
  }
  pt(r, 3, 0, v0), pt(r, 3, 1, v1);
  return c.setv(rd, r), true;
}

// Scalar floating point the lifted code never needed here: FMOV (immediate), conversions to and from integers, FCMP,
// FCMPE, FCCMP, FCCMPE, FCSEL; single and double precision.
static bool holds(const State *st, int cc) {  // a condition, from NZCV
  const bool n = st->sr.n, z = st->sr.z, c = st->sr.c, v = st->sr.v;
  bool r;
  switch (cc >> 1) {
    case 0: r = z; break;
    case 1: r = c; break;
    case 2: r = n; break;
    case 3: r = v; break;
    case 4: r = c && !z; break;
    case 5: r = n == v; break;
    case 6: r = !z && n == v; break;
    default: return true;
  }
  return (cc & 1) ? !r : r;
}
static bool fp_scalars(Cpu c, uint32_t w, bool dry) {
  const int rd = w & 31, rn = bits(w, 9, 5), rm = bits(w, 20, 16), type = bits(w, 23, 22);
  const bool d = type == 1;
  const int s = 2 + d;
  if ((w & 0x7F000000) != 0x1E000000 || !(w >> 21 & 1) || type > 1) return false;
  if ((w & 0xFF201FE0) == 0x1E201000) {  // FMOV (immediate): VFPExpandImm
    if (w >> 31 || bits(w, 9, 5)) return false;
    if (dry) return true;
    const uint32_t imm8 = bits(w, 20, 13);
    const int e = d ? 11 : 8, f = d ? 52 : 23;
    const uint64_t sign = imm8 >> 7, b6 = imm8 >> 6 & 1;
    const uint64_t exp = (b6 ^ 1) << (e - 1) | (b6 ? (1ULL << (e - 3)) - 1 : 0) << 2 | (imm8 >> 4 & 3);
    const uint64_t frac = (uint64_t) (imm8 & 15) << (f - 4);
    return c.scalar(rd, s, sign << (e + f) | exp << f | frac), true;
  }
  if ((w & 0x7F20FC00) == 0x1E200000) {  // between floating point and integers
    const int rmode = bits(w, 20, 19), op = bits(w, 18, 16);
    const bool sf = w >> 31;
    if (op == 2 || op == 3) {  // SCVTF, UCVTF
      if (rmode) return false;
      if (dry) return true;
      const bool u = op & 1;
      const uint64_t v = sf ? c.x(rn) : u ? (uint32_t) c.x(rn) : (uint64_t) (int32_t) c.x(rn);
      return c.scalar(rd, s, FP(from_int, d, v, u, 0)), true;
    }
    if (op > 5 || (op >= 4 && rmode)) return false;  // (FMOV: copies)
    if (dry) return true;
    static const char modes[] = "npmz";
    return c.setx(rd, FP(to_int, d, ug(c.v(rn), s, 0), sf ? 64 : 32, op & 1, op >= 4 ? 'a' : modes[rmode], 0)), true;
  }
  if (w >> 29 & 7) return false;
  auto compare = [&](uint64_t x, uint64_t y) {  // NZCV: unordered 0011, equal 0110, less 1000, greater 0010
    if (FP(is_nan, d, x) || FP(is_nan, d, y)) return 3;
    const bool eq = FP(fp_cmp, d, 0, x, y), ge = FP(fp_cmp, d, 1, x, y);
    return eq ? 6 : ge ? 2 : 8;
  };
  auto set = [&](int nzcv) { c.st->sr.n = nzcv >> 3 & 1, c.st->sr.z = nzcv >> 2 & 1, c.st->sr.c = nzcv >> 1 & 1, c.st->sr.v = nzcv & 1; };
  if ((w & 0xFF20FC07) == 0x1E202000) {  // FCMP, FCMPE (against Rm, or zero)
    if ((w & 8) && rm) return false;
    if (dry) return true;
    return set(compare(ug(c.v(rn), s, 0), w & 8 ? 0 : ug(c.v(rm), s, 0))), true;
  }
  if ((w & 0xFF200C00) == 0x1E200400) {  // FCCMP, FCCMPE
    if (dry) return true;
    return set(holds(c.st, bits(w, 15, 12)) ? compare(ug(c.v(rn), s, 0), ug(c.v(rm), s, 0)) : (int) (w & 15)), true;
  }
  if ((w & 0xFF200C00) == 0x1E200C00) {  // FCSEL
    if (dry) return true;
    return c.scalar(rd, s, ug(c.v(holds(c.st, bits(w, 15, 12)) ? rn : rm), s, 0)), true;
  }
  return false;
}

// Advanced SIMD copy: DUP (element, general), INS (general, element), SMOV, UMOV; EXT; FMOV (general).
static bool copies(Cpu c, uint32_t w, bool dry) {
  const int rd = w & 31, rn = bits(w, 9, 5);
  const bool q = w >> 30 & 1;
  switch (w & 0xFFFFFC00) {  // FMOV (general): the bits, between a general and a SIMD&FP register
    case 0x1EE60000: case 0x9EE60000: return dry || (c.setx(rd, ug(c.v(rn), 1, 0)), true);  // Wd, Hn; Xd, Hn
    case 0x1E260000: return dry || (c.setx(rd, ug(c.v(rn), 2, 0)), true);                      // Wd, Sn
    case 0x9E660000: return dry || (c.setx(rd, ug(c.v(rn), 3, 0)), true);                      // Xd, Dn
    case 0x9EAE0000: return dry || (c.setx(rd, ug(c.v(rn), 3, 1)), true);                      // Xd, Vn.D[1]
    case 0x1EE70000: case 0x9EE70000: return dry || (c.scalar(rd, 1, c.x(rn) & 0xFFFF), true);  // Hd, Wn; Hd, Xn
    case 0x1E270000: return dry || (c.scalar(rd, 2, (uint32_t) c.x(rn)), true);                // Sd, Wn
    case 0x9E670000: return dry || (c.scalar(rd, 3, c.x(rn)), true);                           // Dd, Xn
    case 0x9EAF0000: {                                                                         // Vd.D[1], Xn
      if (dry) return true;
      Vec d = c.v(rd);
      pt(d, 3, 1, c.x(rn));
      return c.setv(rd, d), true;
    }
  }
  if ((w & 0xBFE08400) == 0x2E000000) {  // EXT: bytes from pos of Vm:Vn
    const int pos = bits(w, 14, 11), len = q ? 16 : 8;
    if (!q && pos > 7) return false;
    if (dry) return true;
    const Vec n = c.v(rn), m = c.v(bits(w, 20, 16));
    uint8_t cat[32];
    memcpy(cat, n.b, len), memcpy(cat + len, m.b, len);
    Vec r = {};
    memcpy(r.b, cat + pos, len);
    return c.half(rd, r, q), true;
  }
  if ((w & 0xBFE09C00) == 0x0E000000) {  // TBL, TBX: bytes of 1 to 4 consecutive registers, by index
    if (dry) return true;
    const int len = bits(w, 14, 13) + 1;
    const bool tbx = w >> 12 & 1;
    uint8_t table[64];
    for (int i = 0; i < len; i++) memcpy(table + 16 * i, c.v((rn + i) % 32).b, 16);
    const Vec m = c.v(bits(w, 20, 16)), old = c.v(rd);
    Vec r = {};
    for (int i = 0; i < (q ? 16 : 8); i++) r.b[i] = m.b[i] < 16 * len ? table[m.b[i]] : tbx ? old.b[i] : 0;
    return c.half(rd, r, q), true;
  }
  if ((w & 0x9F3E0C00) == 0x0E300800) {  // across lanes: ADDV, SADDLV, UADDLV, SMAXV, UMAXV, SMINV, UMINV
    const int size = bits(w, 23, 22), op = bits(w, 16, 12), n = (q ? 16 : 8) >> size;
    const bool u = w >> 29 & 1, longer = op == 3;
    if ((op != 3 && op != 10 && op != 26 && !(op == 27 && !u)) || size == 3 || n < 4) return false;
    if (dry) return true;
    const Vec v = c.v(rn);
    uint64_t r = g(v, size, 0, u);
    for (int i = 1; i < n; i++) {
      const uint64_t x = g(v, size, i, u);
      if (op == 3 || op == 27) r += x;
      else if (op == 10) r = u ? std::max(r, x) : (uint64_t) std::max((int64_t) r, (int64_t) x);
      else r = u ? std::min(r, x) : (uint64_t) std::min((int64_t) r, (int64_t) x);
    }
    return c.scalar(rd, size + longer, r & mask(8 << (size + longer))), true;
  }
  if ((w & 0xFFE0FC00) == 0x5E000400) {  // DUP (element), scalar: MOV Vd, Vn.T[i]
    const int imm5 = bits(w, 20, 16), s = __builtin_ctz(imm5 | 32);
    if (s > 3) return false;
    if (dry) return true;
    return c.scalar(rd, s, ug(c.v(rn), s, imm5 >> (s + 1))), true;
  }
  if ((w & 0x9FE08400) != 0x0E000400) return false;
  const int imm5 = bits(w, 20, 16), imm4 = bits(w, 14, 11), s = __builtin_ctz(imm5 | 32);  // s: the element's size
  if (s > 3) return false;
  const int index = imm5 >> (s + 1);
  if (w >> 29 & 1) {  // INS (element)
    if (!q) return false;
    if (dry) return true;
    Vec d = c.v(rd);
    pt(d, s, index, ug(c.v(rn), s, imm4 >> s));
    return c.setv(rd, d), true;
  }
  switch (imm4) {
    case 0:    // DUP (element)
    case 1: {  // DUP (general)
      if (s == 3 && !q) return false;
      if (dry) return true;
      const uint64_t v = imm4 ? c.x(rn) : ug(c.v(rn), s, index);
      Vec r = {};
      for (int i = 0; i < (q ? 16 : 8) >> s; i++) pt(r, s, i, v);
      return c.half(rd, r, q), true;
    }
    case 3: {  // INS (general)
      if (!q) return false;
      if (dry) return true;
      Vec d = c.v(rd);
      pt(d, s, index, c.x(rn));
      return c.setv(rd, d), true;
    }
    case 5: {  // SMOV
      if (s == 3 || (s == 2 && !q)) return false;
      if (dry) return true;
      const uint64_t v = (uint64_t) sg(c.v(rn), s, index);
      return c.setx(rd, q ? v : (uint32_t) v), true;
    }
    case 7:  // UMOV
      if (q ? s != 3 : s == 3) return false;
      if (dry) return true;
      return c.setx(rd, ug(c.v(rn), s, index)), true;
  }
  return false;
}

}  // namespace interp

static bool ecv_interp(State *st, uint32_t w, bool dry) {
  interp::Cpu c{st};
  return interp::loads(c, w, dry) || interp::scalars(c, w, dry) || interp::vectors(c, w, dry) || interp::hashes(c, w, dry) ||
         interp::copies(c, w, dry) || interp::fp_scalars(c, w, dry) ||
         interp::atomics(c, w, dry);
}
