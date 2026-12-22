// See jit_leaf.h. 128-bit vectors (every engine with threads has them) are written with clang's vector types, so
// that the same code runs natively in jit/test/leaf.cpp.
#include "jit_leaf.h"
#include <string.h>

#ifdef __wasm__
#include <wasm_simd128.h>
static inline uint8_t* at(wjit_ref r) { return (uint8_t*) (uintptr_t) (uint32_t) r; }
#else
uint8_t* wjit_leaf_base = nullptr;
static inline uint8_t* at(wjit_ref r) { return wjit_leaf_base + (uint32_t) r; }
#endif

#define INLINE static inline __attribute__((always_inline))
typedef uint8_t V __attribute__((vector_size(16)));
typedef uint16_t V16 __attribute__((vector_size(16)));
typedef uint8_t V8b __attribute__((vector_size(8)));

INLINE V loadv(const uint8_t* p) { V v; memcpy(&v, p, 16); return v; }
INLINE void storev(uint8_t* p, V v) { memcpy(p, &v, 16); }
INLINE uint64_t load8(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }
INLINE uint32_t load4(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
INLINE uint16_t load2(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }
INLINE void store8(uint8_t* p, uint64_t v) { memcpy(p, &v, 8); }
INLINE void store4(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
INLINE void store2(uint8_t* p, uint16_t v) { memcpy(p, &v, 2); }
INLINE bool any(V v) {
#ifdef __wasm__
  return wasm_v128_any_true((v128_t) v);
#else
  uint64_t w[2]; memcpy(w, &v, 16); return (w[0] | w[1]) != 0;
#endif
}
// One bit for each byte whose high bit is set.
INLINE uint32_t signs(V v) {
#ifdef __wasm__
  return wasm_i8x16_bitmask((v128_t) v);
#else
  uint32_t r = 0; for (int i = 0; i < 16; i++) r |= (uint32_t) (v[i] >> 7) << i; return r;
#endif
}

INLINE int length(wjit_ref a) { return (int) load4(at(a) + 8); }
INLINE uint8_t* bytes(wjit_ref a) { return at(a) + 12; }

// The first byte of n that differs, or n.
INLINE uint32_t differs(const uint8_t* a, const uint8_t* b, uint32_t n) {
  uint32_t i = 0;
  for (; i + 16 <= n; i += 16) {
    uint32_t m = signs((V) (loadv(a + i) != loadv(b + i)));
    if (m != 0) return i + (uint32_t) __builtin_ctz(m);
  }
  if (i + 8 <= n) {
    uint64_t x = load8(a + i) ^ load8(b + i);
    if (x != 0) return i + (uint32_t) (__builtin_ctzll(x) >> 3);
    i += 8;
  }
  if (i + 4 <= n) {
    uint32_t x = load4(a + i) ^ load4(b + i);
    if (x != 0) return i + (uint32_t) (__builtin_ctz(x) >> 3);
    i += 4;
  }
  for (; i < n; i++) if (a[i] != b[i]) return i;
  return n;
}

INLINE bool same(const uint8_t* a, const uint8_t* b, uint32_t n) {
  if (n >= 16) {
    for (uint32_t i = 0; i + 16 <= n; i += 16) if (any(loadv(a + i) ^ loadv(b + i))) return false;
    return !any(loadv(a + n - 16) ^ loadv(b + n - 16));
  }
  if (n >= 8) return ((load8(a) ^ load8(b)) | (load8(a + n - 8) ^ load8(b + n - 8))) == 0;
  if (n >= 4) return ((load4(a) ^ load4(b)) | (load4(a + n - 4) ^ load4(b + n - 4))) == 0;
  if (n >= 2) return load2(a) == load2(b) && load2(a + n - 2) == load2(b + n - 2);
  return n == 0 || *a == *b;
}

int wjit_equals_bytes(wjit_ref a, wjit_ref b, int, int, int, int) {
  int n = length(a);
  return n == length(b) && same(bytes(a), bytes(b), (uint32_t) n);
}

// shift: the elements' size (1: chars).
int wjit_array_equals(wjit_ref a, wjit_ref b, int shift, int, int, int) {
  if (a == b) return 1;
  if (a == 0 || b == 0) return 0;
  int n = length(a);
  return n == length(b) && same(bytes(a), bytes(b), (uint32_t) n << shift);
}

int wjit_compare_latin1(wjit_ref a, wjit_ref b, int, int, int, int) {
  int la = length(a), lb = length(b);
  uint32_t n = (uint32_t) (la < lb ? la : lb), i = differs(bytes(a), bytes(b), n);
  return i == n ? la - lb : (int) bytes(a)[i] - (int) bytes(b)[i];
}

int wjit_compare_utf16(wjit_ref a, wjit_ref b, int, int, int, int) {
  int la = length(a) >> 1, lb = length(b) >> 1;
  uint32_t n = (uint32_t) (la < lb ? la : lb) << 1, i = differs(bytes(a), bytes(b), n) & ~1u;
  return i == n ? la - lb : (int) load2(bytes(a) + i) - (int) load2(bytes(b) + i);
}

int wjit_index_of_byte(wjit_ref a, int ch, int from, int max, int, int) {
  const uint8_t* p = bytes(a);
  uint8_t c = (uint8_t) ch;
  int i = from;
  V all = (V) {} + c;
  for (; i <= max - 16; i += 16) {
    uint32_t m = signs((V) (loadv(p + i) == all));
    if (m != 0) return i + __builtin_ctz(m);
  }
  for (; i < max; i++) if (p[i] == c) return i;
  return -1;
}

int wjit_index_of_char(wjit_ref a, int ch, int from, int max, int, int) {
  if ((uint32_t) ch > 0xffff) return -1;  // a char never equals it
  const uint8_t* p = bytes(a);
  int i = from;
  V16 all = (V16) {} + (uint16_t) ch;
  for (; i <= max - 8; i += 8) {
    uint32_t m = signs((V) ((V16) loadv(p + 2 * (intptr_t) i) == all));
    if (m != 0) return i + (__builtin_ctz(m) >> 1);
  }
  for (; i < max; i++) if (load2(p + 2 * (intptr_t) i) == ch) return i;
  return -1;
}

int wjit_index_of_latin1(wjit_ref a, int a_to, wjit_ref b, int b_to, int from, int) {
  if (b_to == 0) return 0;
  const uint8_t* p = bytes(a);
  const uint8_t* q = bytes(b);
  int max = a_to - b_to;
  for (int i = from; i <= max; i++) {
    i = wjit_index_of_byte(a, q[0], i, max + 1, 0, 0);
    if (i < 0) return -1;
    if (same(p + i, q, (uint32_t) b_to)) return i;
  }
  return -1;
}

int wjit_inflate(wjit_ref src, int src_off, wjit_ref dst, int dst_off, int len, int) {
  const uint8_t* s = bytes(src) + src_off;
  uint8_t* d = bytes(dst) + 2 * (intptr_t) dst_off;
  int i = 0;
  for (; i <= len - 8; i += 8) {
    V8b x; memcpy(&x, s + i, 8);
    V16 y = __builtin_convertvector(x, V16);
    storev(d + 2 * (intptr_t) i, (V) y);
  }
  for (; i < len; i++) store2(d + 2 * (intptr_t) i, s[i]);
  return 1;
}

// 16-bit chars to bytes while they are below `limit` (0x80 or 0x100): how many.
INLINE int narrow(wjit_ref src, int src_off, wjit_ref dst, int dst_off, int len, uint16_t limit) {
  const uint8_t* s = bytes(src) + 2 * (intptr_t) src_off;
  uint8_t* d = bytes(dst) + dst_off;
  V16 high = (V16) {} + (uint16_t) ~(limit - 1);
  int i = 0;
  for (; i <= len - 8; i += 8) {
    V16 x = (V16) loadv(s + 2 * (intptr_t) i);
    if (any((V) (x & high))) break;
    V8b y = __builtin_convertvector(x, V8b);
    memcpy(d + i, &y, 8);
  }
  for (; i < len; i++) {
    uint16_t c = load2(s + 2 * (intptr_t) i);
    if (c >= limit) return i;
    d[i] = (uint8_t) c;
  }
  return len;
}
int wjit_compress(wjit_ref src, int src_off, wjit_ref dst, int dst_off, int len, int) { return narrow(src, src_off, dst, dst_off, len, 0x100); }
int wjit_encode_ascii(wjit_ref src, int src_off, wjit_ref dst, int dst_off, int len, int) {
  return len <= 0 ? 0 : narrow(src, src_off, dst, dst_off, len, 0x80);
}

int wjit_get_chars(wjit_ref src, int begin, int end, wjit_ref dst, int dst_begin, int) {
  if (end > begin) wjit_move(bytes(dst) + 2 * (intptr_t) dst_begin, bytes(src) + 2 * (intptr_t) begin, 2 * (uint32_t) (end - begin));
  return 1;
}

int wjit_count_positives(wjit_ref a, int off, int len, int, int, int) {
  const uint8_t* p = bytes(a) + off;
  int i = 0;
  for (; i <= len - 16; i += 16) {
    uint32_t m = signs(loadv(p + i));
    if (m != 0) return i + __builtin_ctz(m);
  }
  for (; i < len; i++) if (p[i] & 0x80) return i;
  return len;
}

template <typename T> INLINE int hash(const uint8_t* p, int n, int h0) {
  uint32_t h = (uint32_t) h0;
  int i = 0;
  auto e = [&](int k) { T v; memcpy(&v, p + (intptr_t) k * sizeof(T), sizeof(T)); return (uint32_t) (int32_t) v; };
  for (; i <= n - 4; i += 4) h = h * 923521u + e(i) * 29791u + e(i + 1) * 961u + e(i + 2) * 31u + e(i + 3);
  for (; i < n; i++) h = 31 * h + e(i);
  return (int) h;
}
int wjit_hash_code(wjit_ref a, int from, int len, int h, int basic_type, int) {
  const uint8_t* p = bytes(a);
  switch (basic_type) {
    case 4: return hash<uint8_t>(p + from, len, h);
    case 5: return hash<uint16_t>(p + 2 * (intptr_t) from, len, h);
    case 8: return hash<int8_t>(p + from, len, h);
    case 9: return hash<int16_t>(p + 2 * (intptr_t) from, len, h);
    default: return hash<int32_t>(p + 4 * (intptr_t) from, len, h);
  }
}

// a_off and b_off are Unsafe's: from the object, or absolute when it is null. All of the len elements are
// compared: the answer is the first that differs, or ~0 (none left to compare).
int wjit_mismatch(wjit_ref a, int a_off, wjit_ref b, int b_off, int len, int shift) {
  uint32_t n = (uint32_t) len << shift;
  uint32_t i = differs(at((wjit_ref) ((uint32_t) a + (uint32_t) a_off)), at((wjit_ref) ((uint32_t) b + (uint32_t) b_off)), n);
  return i == n ? ~0 : (int) (i >> shift);
}

// CRC32's polynomial and CRC32C's, reflected: eight bytes a step.
struct Crc {
  uint32_t t[8][256];
  constexpr Crc(uint32_t poly) : t() {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = c & 1 ? poly ^ (c >> 1) : c >> 1;
      t[0][i] = c;
    }
    for (int i = 0; i < 256; i++) for (int k = 1; k < 8; k++) t[k][i] = (t[k - 1][i] >> 8) ^ t[0][t[k - 1][i] & 0xff];
  }
  uint32_t run(uint32_t c, const uint8_t* p, int n) const {
    for (; n >= 8; n -= 8, p += 8) {
      uint32_t a = load4(p) ^ c, b = load4(p + 4);
      c = t[7][a & 0xff] ^ t[6][a >> 8 & 0xff] ^ t[5][a >> 16 & 0xff] ^ t[4][a >> 24] ^ t[3][b & 0xff] ^ t[2][b >> 8 & 0xff] ^ t[1][b >> 16 & 0xff] ^ t[0][b >> 24];
    }
    for (; n > 0; n--, p++) c = (c >> 8) ^ t[0][(c ^ *p) & 0xff];
    return c;
  }
};
static constexpr Crc crc32(0xedb88320u), crc32c(0x82f63b78u);
int wjit_crc32(int crc, int b, int, int, int, int) { uint8_t x = (uint8_t) b; return (int) ~crc32.run(~(uint32_t) crc, &x, 1); }
int wjit_crc32_bytes(int crc, wjit_ref b, int off, int len, int, int) { return (int) ~crc32.run(~(uint32_t) crc, bytes(b) + off, len); }
int wjit_crc32_memory(int crc, int address, int off, int len, int, int) { return (int) ~crc32.run(~(uint32_t) crc, at(address) + off, len); }
int wjit_crc32c_bytes(int crc, wjit_ref b, int off, int end, int, int) { return (int) crc32c.run((uint32_t) crc, bytes(b) + off, end - off); }
int wjit_crc32c_memory(int crc, int address, int off, int end, int, int) { return (int) crc32c.run((uint32_t) crc, at(address) + off, end - off); }

// ---------------------------------------------------------------------------------------------

void wjit_move(uint8_t* to, const uint8_t* from, uint32_t n) {
  // Up to 64 bytes: all read before any is written, so an overlap does not matter.
  if (n <= 16) {
    if (n >= 8) { uint64_t a = load8(from), b = load8(from + n - 8); store8(to, a); store8(to + n - 8, b); }
    else if (n >= 4) { uint32_t a = load4(from), b = load4(from + n - 4); store4(to, a); store4(to + n - 4, b); }
    else if (n >= 2) { uint16_t a = load2(from), b = load2(from + n - 2); store2(to, a); store2(to + n - 2, b); }
    else if (n == 1) *to = *from;
    return;
  }
  if (n <= 32) { V a = loadv(from), b = loadv(from + n - 16); storev(to, a); storev(to + n - 16, b); return; }
  if (n <= 64) {
    V a = loadv(from), b = loadv(from + 16), c = loadv(from + n - 32), d = loadv(from + n - 16);
    storev(to, a); storev(to + 16, b); storev(to + n - 32, c); storev(to + n - 16, d);
    return;
  }
  if ((uintptr_t) to - (uintptr_t) from >= n) {  // forwards: the end, read first, is written last
    V last = loadv(from + n - 16);
    uint32_t i = 0;
    for (; i + 64 <= n; i += 64) {
      V a = loadv(from + i), b = loadv(from + i + 16), c = loadv(from + i + 32), d = loadv(from + i + 48);
      storev(to + i, a); storev(to + i + 16, b); storev(to + i + 32, c); storev(to + i + 48, d);
    }
    for (; i + 16 <= n; i += 16) storev(to + i, loadv(from + i));
    if (i < n) storev(to + n - 16, last);
  } else {
    V first = loadv(from);
    uint32_t i = n;
    for (; i >= 64; i -= 64) {
      V a = loadv(from + i - 16), b = loadv(from + i - 32), c = loadv(from + i - 48), d = loadv(from + i - 64);
      storev(to + i - 16, a); storev(to + i - 32, b); storev(to + i - 48, c); storev(to + i - 64, d);
    }
    for (; i >= 16; i -= 16) storev(to + i - 16, loadv(from + i - 16));
    if (i > 0) storev(to, first);
  }
}
