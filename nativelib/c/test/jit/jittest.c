// The JIT's test (test/jit.sh): integer work of every kind, as an arm64 library. jit_test writes a report that must be the
// same as the arm64 program's; jit_bench is the work that is timed.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint64_t V[] = {0, 1, 2, 3, 7, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff,
                             0x100000000ULL, 0x123456789abcdef0ULL, 0x7fffffffffffffffULL, 0x8000000000000000ULL,
                             0xfffffffffffffffeULL, 0xffffffffffffffffULL, 12345, 0xdeadbeef, 0x5555555555555555ULL};
#define NV (sizeof V / sizeof V[0])

static uint64_t h, *rec;
static size_t nrec;
static void mix(uint64_t v) {
  h = (h ^ v) * 0x100000001b3ULL;
  if (rec) rec[nrec++] = v;
}

__attribute__((noinline)) static uint64_t f_add(uint64_t a, uint64_t b) { return a + b; }
__attribute__((noinline)) static uint64_t f_sub(uint64_t a, uint64_t b) { return a - b; }
__attribute__((noinline)) static uint64_t f_mul(uint64_t a, uint64_t b) { return a * b; }
__attribute__((noinline)) static uint64_t f_xor(uint64_t a, uint64_t b) { return a ^ (b << 7) ^ (b >> 3); }
typedef uint64_t (*op2)(uint64_t, uint64_t);
static op2 OPS[] = {f_add, f_sub, f_mul, f_xor};

static int cmp_u64(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *) a, y = *(const uint64_t *) b;
  return x < y ? -1 : x > y;
}

__attribute__((noinline)) static int classify(int k) {  // a jump table
  switch (k) {
    case 0: return 11; case 1: return 23; case 2: return 37; case 3: return 41; case 4: return 59;
    case 5: return 61; case 6: return 79; case 7: return 83; case 8: return 97; case 9: return 101;
    default: return -1;
  }
}
__attribute__((noinline)) static uint64_t fib(int n) { return n < 2 ? (uint64_t) n : fib(n - 1) + fib(n - 2); }

struct bits {
  unsigned a : 3;
  signed b : 5;
  unsigned c : 12;
  signed d : 20;
  unsigned long long e : 24;
};

static int counter;

static void op_body(int op, uint64_t a, uint64_t b);

size_t jit_test(char *out, size_t n) {
  size_t at = 0;
#define P(...) at += snprintf(out + at, n - at, __VA_ARGS__)
  // 64 and 32 bits: arithmetic, shifts, comparisons, division by everything (0 and -1 included).
  const char *names[] = {"add", "sub", "mul", "udiv", "sdiv", "urem", "srem", "shifts", "w add", "w mul", "w udiv",
                         "w sdiv", "w shifts", "compare", "minmax", "mulh"};
  for (int op = 0; op < 16; op++) {
    h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < NV; i++)
      for (size_t j = 0; j < NV; j++) {
        op_body(op, V[i], V[j]);
      }
    P("%-10s %016llx\n", names[op], (unsigned long long) h);
  }
  // Bits: counts, reversal, byte order, bitfields, extension.
  h = 0xcbf29ce484222325ULL;
  for (size_t i = 0; i < NV; i++) {
    uint64_t a = V[i];
    mix(a ? (uint64_t) __builtin_clzll(a) : 64);
    mix(a ? (uint64_t) __builtin_ctzll(a) : 64);
    mix((uint32_t) a ? (uint64_t) __builtin_clz((uint32_t) a) : 32);
    mix(__builtin_bswap64(a)); mix(__builtin_bswap32((uint32_t) a)); mix(__builtin_bswap16((uint16_t) a));
    mix(__builtin_bitreverse64(a)); mix(__builtin_bitreverse32((uint32_t) a));
    mix((uint64_t) (int64_t) (int8_t) a); mix((uint64_t) (int64_t) (int16_t) a); mix((uint64_t) (int64_t) (int32_t) a);
    mix(__builtin_clrsbll((long long) a));
    struct bits s;  // (16 bytes: e starts a unit of its own)
    memset(&s, 0, sizeof s);
    memcpy(&s, &a, 8);
    s.c += 3, s.b -= 1;
    mix(s.a); mix((uint64_t) (int64_t) s.b); mix(s.c); mix((uint64_t) (int64_t) s.d); mix(s.e);
    s.d = (int) a, s.e = a >> 7;
    uint64_t back = 0;
    memcpy(&back, &s, sizeof s < 8 ? sizeof s : 8);
    mix(back);
  }
  P("%-10s %016llx\n", "bits", (unsigned long long) h);
  // Control: a jump table, recursion, calls through pointers.
  h = 0xcbf29ce484222325ULL;
  for (int k = -2; k < 14; k++) mix((uint64_t) classify(k));
  mix(fib(20));
  for (size_t i = 0; i < NV; i++) mix(OPS[i & 3](V[i], V[(i * 7) % NV]));
  P("%-10s %016llx\n", "control", (unsigned long long) h);
  // Memory: the C library's functions, qsort calling back into the library, structures, atomics.
  uint64_t arr[NV];
  memcpy(arr, V, sizeof arr);
  qsort(arr, NV, sizeof arr[0], cmp_u64);
  h = 0xcbf29ce484222325ULL;
  for (size_t i = 0; i < NV; i++) mix(arr[i]);
  char text[64];
  memset(text, 'x', sizeof text);
  strcpy(text, "translated while it runs");
  mix(strlen(text)); mix((uint64_t) strcmp(text, "translated")); mix((uint64_t) text[20]);
  for (int i = 0; i < 1000; i++) __atomic_fetch_add(&counter, i, __ATOMIC_SEQ_CST);
  int expected = counter;
  mix((uint64_t) __atomic_compare_exchange_n(&counter, &expected, 7, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
  mix((uint64_t) counter);
  P("%-10s %016llx\n", "memory", (unsigned long long) h);
  return at;
}

static void op_body(int op, uint64_t a, uint64_t b) {
  int64_t sa = (int64_t) a, sb = (int64_t) b;
  uint32_t wa = (uint32_t) a, wb = (uint32_t) b;
  int32_t swa = (int32_t) wa, swb = (int32_t) wb;
  switch (op) {
    case 0: mix(a + b); mix(a + 0x123); mix(a + (b << 3)); break;
    case 1: mix(a - b); mix(a - 0x7ff000); mix(a - (b >> 9)); break;
    case 2: mix(a * b); mix(a * 3 + b); mix(a * b - a); break;
    case 3: mix(b ? a / b : 0); break;
    case 4: mix(sb && !(sa == INT64_MIN && sb == -1) ? (uint64_t) (sa / sb) : 0); break;
    case 5: mix(b ? a % b : 0); break;
    case 6: mix(sb && !(sa == INT64_MIN && sb == -1) ? (uint64_t) (sa % sb) : 0); break;
    case 7: mix(a << (b & 63)); mix(a >> (b & 63)); mix((uint64_t) (sa >> (b & 63))); mix(a << 13 | a >> 51); break;
    case 8: mix(wa + wb); mix((uint32_t) (wa - wb)); mix((uint64_t) (int64_t) (swa + swb)); break;
    case 9: mix(wa * wb); mix((uint64_t) swa * (uint64_t) swb); mix((uint64_t) ((int64_t) swa * swb)); break;
    case 10: mix(wb ? wa / wb : 0); mix(wb ? wa % wb : 0); break;
    case 11: mix(swb && !(swa == INT32_MIN && swb == -1) ? (uint32_t) (swa / swb) : 0); break;
    case 12: mix(wa << (wb & 31)); mix(wa >> (wb & 31)); mix((uint32_t) (swa >> (wb & 31))); mix(wa << 5 | wa >> 27); break;
    case 13: mix((a < b) | (sa < sb) << 1 | (wa < wb) << 2 | (swa < swb) << 3 | (a == b) << 4 | (sa >= sb) << 5 |
                 (a > 5 && b < 100) << 6 | (wa != wb || a == 7) << 7); break;
    case 14: mix(a < b ? a : b); mix(sa > sb ? a : b); mix(a == b ? a + 1 : ~b); mix(sa < 0 ? -sa : sa); break;
    case 15: mix((uint64_t) (((unsigned __int128) a * b) >> 64)); mix((uint64_t) (((__int128) sa * sb) >> 64)); break;
  }
}

// Every value op mixes, for every pair, in out (test/jit.sh's probe).
size_t jit_record(int op, uint64_t *out) {
  rec = out, nrec = 0;
  for (size_t i = 0; i < NV; i++)
    for (size_t j = 0; j < NV; j++) op_body(op, V[i], V[j]);
  rec = 0;
  return nrec;
}

// Timed: a sieve, a table-driven CRC, a small matrix product.
uint64_t jit_bench(uint64_t rounds) {
  static uint8_t sieve[1 << 16];
  static uint32_t table[256];
  static uint32_t A[32][32], B[32][32], C[32][32];
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >> 1) : c >> 1;
    table[i] = c;
  }
  uint64_t r = 0;
  for (uint64_t round = 0; round < rounds; round++) {
    memset(sieve, 0, sizeof sieve);
    for (uint32_t i = 2; i * i < sizeof sieve; i++)
      if (!sieve[i])
        for (uint32_t j = i * i; j < sizeof sieve; j += i) sieve[j] = 1;
    uint32_t primes = 0;
    for (uint32_t i = 2; i < sizeof sieve; i++) primes += !sieve[i];
    uint32_t crc = ~0u;
    for (uint32_t i = 0; i < sizeof sieve; i++) crc = table[(crc ^ (uint8_t) (i * 31 + round)) & 0xff] ^ (crc >> 8);
    for (int i = 0; i < 32; i++)
      for (int j = 0; j < 32; j++) A[i][j] = i * 3 + j + (uint32_t) round, B[i][j] = i ^ j;
    for (int i = 0; i < 32; i++)
      for (int j = 0; j < 32; j++) {
        uint32_t s = 0;
        for (int k = 0; k < 32; k++) s += A[i][k] * B[k][j];
        C[i][j] = s;
      }
    r = r * 31 + primes + crc + C[round & 31][7];
  }
  return r;
}

#ifdef REFERENCE
int main(int argc, char **argv) {
  static char out[8192];
  fwrite(out, 1, jit_test(out, sizeof out), stdout);
  printf("bench %016llx\n", (unsigned long long) jit_bench(3));
  return 0;
}
#endif
