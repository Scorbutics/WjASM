// The leaves (jit/jit_leaf.h) against the Java code each stands for, transcribed below: random arrays, every
// small length, offsets that make them unaligned, overlaps. Built and run by jit/test/leaf.sh.
#include "../jit_leaf.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static uint8_t memory[1 << 20] __attribute__((aligned(16)));
static uint32_t top_ = 16;
static int checks = 0, wrong = 0;
static uint64_t seed = 88172645463325252ull;
static uint32_t rnd() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (uint32_t) (seed >> 16); }
static int below(int n) { return (int) (rnd() % (uint32_t) n); }

static wjit_ref array(int length, int size) {
  if (top_ + 64 + (uint32_t) (length * size) > sizeof memory) top_ = 16;
  wjit_ref r = (wjit_ref) top_;
  memcpy(memory + r + 8, &length, 4);
  top_ = (top_ + 12 + (uint32_t) (length * size) + 15) & ~7u;
  return r;
}
template <typename T> static T* el(wjit_ref r) { return (T*) (memory + r + 12); }
static int len(wjit_ref r) { int n; memcpy(&n, memory + r + 8, 4); return n; }
static void is(const char* what, long got, long want) {
  checks++;
  if (got != want && wrong++ < 20) printf("%s: %ld, not %ld\n", what, got, want);
}

static wjit_ref latin(int n, int mode) {  // mode 0: any byte; 1: positive; 2: few letters
  wjit_ref a = array(n, 1);
  for (int i = 0; i < n; i++) el<uint8_t>(a)[i] = (uint8_t) (mode == 2 ? 'a' + below(2) : rnd() & (mode == 1 ? 0x7f : 0xff));
  return a;
}
static wjit_ref copy(wjit_ref a, int size) { wjit_ref b = array(len(a), size); memcpy(el<char>(b), el<char>(a), (size_t) len(a) * size); return b; }
static int cmp(const uint8_t* a, int la, const uint8_t* b, int lb) {
  for (int i = 0; i < la && i < lb; i++) if (a[i] != b[i]) return a[i] - b[i];
  return la - lb;
}
static int cmp16(const uint16_t* a, int la, const uint16_t* b, int lb) {
  for (int i = 0; i < la && i < lb; i++) if (a[i] != b[i]) return a[i] - b[i];
  return la - lb;
}

static void strings(int n) {
  wjit_ref a = latin(n, below(3)), b = copy(a, 1);
  if (n > 0 && below(2)) el<uint8_t>(b)[below(n)] ^= 1 << below(8);
  is("equals", wjit_equals_bytes(a, b, 0, 0, 0, 0), memcmp(el<char>(a), el<char>(b), n) == 0);
  is("array equals", wjit_array_equals(a, b, 0, 0, 0, 0), memcmp(el<char>(a), el<char>(b), n) == 0);
  is("array equals null", wjit_array_equals(a, 0, 0, 0, 0, 0), 0);
  is("array equals null null", wjit_array_equals(0, 0, 0, 0, 0, 0), 1);
  wjit_ref c = latin(below(40), 2);
  is("equals other", wjit_equals_bytes(a, c, 0, 0, 0, 0), len(a) == len(c) && memcmp(el<char>(a), el<char>(c), n) == 0);
  is("compare", wjit_compare_latin1(a, b, 0, 0, 0, 0), cmp(el<uint8_t>(a), n, el<uint8_t>(b), n));
  is("compare other", wjit_compare_latin1(a, c, 0, 0, 0, 0), cmp(el<uint8_t>(a), n, el<uint8_t>(c), len(c)));
  is("compare16", wjit_compare_utf16(a, b, 0, 0, 0, 0), cmp16(el<uint16_t>(a), n / 2, el<uint16_t>(b), n / 2));
  is("compare16 other", wjit_compare_utf16(a, c, 0, 0, 0, 0), cmp16(el<uint16_t>(a), n / 2, el<uint16_t>(c), len(c) / 2));
  int from = below(n + 1), to = from + below(n + 1 - from), ch = n > 0 && below(3) ? el<uint8_t>(a)[below(n)] : below(256);
  int want = -1;
  for (int i = from; i < to; i++) if (el<uint8_t>(a)[i] == ch) { want = i; break; }
  is("index of byte", wjit_index_of_byte(a, ch, from, to, 0, 0), want);
  int f16 = from / 2, t16 = to / 2, ch16 = n > 1 && below(3) ? el<uint16_t>(a)[below(n / 2)] : (int) (rnd() % 0x11000);
  want = -1;
  for (int i = f16; i < t16; i++) if (el<uint16_t>(a)[i] == ch16) { want = i; break; }
  is("index of char", wjit_index_of_char(a, ch16, f16, t16, 0, 0), want);
  wjit_ref h = latin(n, 2), nd = latin(below(6), 2);
  want = -1;
  if (len(nd) == 0) want = 0;
  else for (int i = from; i <= to - len(nd); i++) if (memcmp(el<char>(h) + i, el<char>(nd), len(nd)) == 0) { want = i; break; }
  is("index of latin1", wjit_index_of_latin1(h, to, nd, len(nd), from, 0), want);
  want = to - from;
  for (int i = from; i < to; i++) if (el<int8_t>(a)[i] < 0) { want = i - from; break; }
  is("count positives", wjit_count_positives(a, from, to - from, 0, 0, 0), want);

  // Inflate, and back.
  int k = to - from, at = below(5);
  wjit_ref wide = array(at + k + 3, 2), byte = array(at + k + 3, 1);
  memset(el<char>(wide), 0x55, 2 * (at + k + 3)); memset(el<char>(byte), 0x55, at + k + 3);
  is("inflate", wjit_inflate(a, from, wide, at, k, 0), 1);
  for (int i = 0; i < at + k + 3; i++) is("inflated", el<uint16_t>(wide)[i], i < at || i >= at + k ? 0x5555 : el<uint8_t>(a)[from + i - at]);
  wjit_ref chars = array(at + k + 3, 2);
  is("get chars", wjit_get_chars(wide, at, at + k, chars, 1, 0), 1);
  is("got chars", memcmp(el<uint16_t>(chars) + 1, el<uint16_t>(wide) + at, 2 * k), 0);
  for (int limit = 0x80; limit <= 0x100; limit *= 2) {
    if (k > 0 && below(2)) el<uint16_t>(wide)[at + below(k)] = (uint16_t) (limit + below(0x10000 - limit));
    want = 0;
    while (want < k && el<uint16_t>(wide)[at + want] < limit) want++;
    is("narrow", limit == 0x100 ? wjit_compress(wide, at, byte, at, k, 0) : wjit_encode_ascii(wide, at, byte, at, k, 0), want);
    for (int i = 0; i < want; i++) is("narrowed", el<uint8_t>(byte)[at + i], (uint8_t) el<uint16_t>(wide)[at + i]);
    for (int i = at + k; i < at + k + 3; i++) is("beyond", el<uint8_t>(byte)[i], 0x55);
  }

  int types[] = {4, 5, 8, 9, 10}, sizes[] = {1, 2, 1, 2, 4};
  for (int t = 0; t < 5; t++) {
    int n1 = n / sizes[t], f = below(n1 + 1), l = below(n1 + 1 - f);
    uint32_t h0 = rnd(), hh = h0;
    for (int i = f; i < f + l; i++) hh = 31 * hh + (uint32_t) (t == 0 ? el<uint8_t>(a)[i] : t == 1 ? el<uint16_t>(a)[i] : t == 2 ? el<int8_t>(a)[i] : t == 3 ? el<int16_t>(a)[i] : el<int32_t>(a)[i]);
    is("hash", wjit_hash_code(a, f, l, (int) h0, types[t], 0), (int) hh);
  }
  for (int shift = 0; shift < 4; shift++) {
    int l = k >> shift, w = ~0;
    int off = below(n - k + 1);
    memcpy(el<char>(b), el<char>(a), n);
    if (k > 0 && below(2)) el<uint8_t>(b)[off + below(k)] ^= 0x10;
    for (int i = 0; i < l; i++) if (memcmp(el<char>(a) + off + (i << shift), el<char>(b) + off + (i << shift), 1 << shift) != 0) { w = i; break; }
    is("mismatch", wjit_mismatch(a, 12 + off, b, 12 + off, l, shift), w);
  }
  uint32_t crc = rnd(), c1 = ~crc, c2 = crc;
  int f = below(n + 1), l = below(n + 1 - f);
  for (int i = f; i < f + l; i++) for (int bit = 0; bit < 8; bit++) {
    uint32_t v = el<uint8_t>(a)[i] >> bit & 1;
    c1 = c1 >> 1 ^ ((c1 ^ v) & 1 ? 0xedb88320u : 0); c2 = c2 >> 1 ^ ((c2 ^ v) & 1 ? 0x82f63b78u : 0);
  }
  is("crc32", wjit_crc32_bytes((int) crc, a, f, l, 0, 0), (int) ~c1);
  is("crc32c", wjit_crc32c_bytes((int) crc, a, f, f + l, 0, 0), (int) c2);
  if (l == 1) is("crc32 of one", wjit_crc32((int) crc, el<uint8_t>(a)[f] | 0x700, 0, 0, 0, 0), (int) ~c1);
}

static void moves(int n) {
  static uint8_t a[4096] __attribute__((aligned(16))), b[4096];
  int from = below(300), to = below(2) ? from - from % 8 + below(80) : below(300);
  for (size_t i = 0; i < sizeof a; i++) a[i] = b[i] = (uint8_t) rnd();
  wjit_move(a + to, a + from, (uint32_t) n);
  memmove(b + to, b + from, (size_t) n);
  is("move", memcmp(a, b, sizeof a), 0);
}

int main() {
  wjit_leaf_base = memory;
  for (int r = 0; r < 300; r++) for (int n = 0; n < 70; n++) { strings(n); moves(n + (r % 4) * below(500)); }
  printf("leaves: %d checks, %d wrong\n", checks, wrong);
  return wrong != 0;
}
