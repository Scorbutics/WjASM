// Runs every conformance test of gen.py over a few inputs and prints the output registers.
//   oracle:     linked with conform.S (static arm64, under unkernel)
//   TRANSLATED: calls the tests of the translated conform.so through nativelib/c/rt
//   and JIT:    conform.so (argv[1]) with no module: translated as it runs (rt/jit.inc; conform/jit.sh)
#include <signal.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NIN 6
static uint64_t lcg = 0x9e3779b97f4a7c15ULL;
static uint64_t rnd(void) {
  lcg = lcg * 6364136223846793005ULL + 1442695040888963407ULL;
  return lcg ^ (lcg >> 29);
}
static float rf(void) { return (float)(int)(rnd() % 2001 - 1000) / 125.0f; }

// Where arithmetic goes wrong: NaNs, infinities, zeros, denormals, halves, conversion limits; integer limits.
static const uint32_t edge32[] = {
    0x7fc00000, 0xffc12345, 0x7f800001, 0x7f800000, 0xff800000, 0, 0x80000000, 1, 0x80000001, 0x007fffff, 0x00800000,
    0x7f7fffff, 0x3f000000, 0xbf000000, 0x3fc00000, 0x40200000, 0xc0200000, 0x4effffff, 0x4f000000, 0xcf000000, 0x4f800000,
    0x5f000000, 0xdf000000, 0x3effffff, 0x7fffffff, 0xffffffff, 0x7fff8000, 0x00ff00ff, 0x80808080, 0x7f7f7f7f, 0x1f, 0x20};
static const uint64_t edge64[] = {
    0x7ff8000000000000, 0xfff8000000012345, 0x7ff0000000000001, 0x7ff0000000000000, 0xfff0000000000000, 0, 0x8000000000000000,
    1, 0x000fffffffffffff, 0x0010000000000000, 0x7fefffffffffffff, 0x3fe0000000000000, 0xbfe0000000000000, 0x3ff8000000000000,
    0x4004000000000000, 0xc004000000000000, 0x41dfffffffc00000, 0x41e0000000000000, 0xc1e0000000000000, 0x41f0000000000000,
    0x43e0000000000000, 0xc3e0000000000000, 0x43f0000000000000, 0x3fdfffffffffffff, 0x7fffffffffffffff, 0xffffffffffffffff,
    0x47efffffffffffff, 0x3690000000000000, 0x7fffffff, 0x80000000, 0x3f, 0x40};

// Input k: 0 random bits, 1 small floats (f32 lanes), 2 small doubles, 3 small integers, 4 edge32, 5 edge64.
static void fill(uint8_t *in, int k) {
  for (int i = 0; i < 768 / 8; i++) ((uint64_t *)in)[i] = rnd();
  if (k == 1) for (int i = 256; i < 768; i += 4) { float f = rf(); memcpy(in + i, &f, 4); }
  if (k == 2) for (int i = 256; i < 768; i += 8) { double d = rf(); memcpy(in + i, &d, 8); }
  if (k == 3) for (int i = 0; i < 768; i += 8) ((uint64_t *)in)[i / 8] = rnd() % 257;
  if (k == 4) for (int i = 0; i < 768; i += 4) memcpy(in + i, &edge32[(rnd() >> 7) % 32], 4);
  if (k == 5) for (int i = 0; i < 768; i += 8) memcpy(in + i, &edge64[(rnd() >> 7) % 32], 8);
  if (k & 1) ((uint64_t *)in)[31] = ((uint64_t *)in)[30];  // equal words: Z set
}

#ifdef TRANSLATED
#include "ecv.h"
#ifndef JIT
ECV_DESC(conform);
#endif
static ecv_lib *lib;
static int untranslated;
static void note(uint32_t w) { untranslated = 1; }
#define T(w, d) {#w, d},
static const struct { const char *w, *d; } tests[] = {
#include "tests.inc"
};
static void call(int i, uint8_t *in, uint8_t *out) {
  char name[16];
  snprintf(name, sizeof name, "t_%s", tests[i].w);
  uint64_t x[2] = {(uint64_t)(uintptr_t)in, (uint64_t)(uintptr_t)out};
  ecv_call(lib, ecv_sym(lib, name), x, 2, 0, 0, 0);
}
#else
#define T(w, d) void t_##w(uint8_t *, uint8_t *);
#include "tests.inc"
#undef T
#define T(w, d) {#w, d, t_##w},
static const struct { const char *w, *d; void (*f)(uint8_t *, uint8_t *); } tests[] = {
#include "tests.inc"
};
static void call(int i, uint8_t *in, uint8_t *out) { tests[i].f(in, out); }
#endif

// An instruction this arm64 (or the translation) faults on is reported, and the rest still run.
static sigjmp_buf fault;
static void on_fault(int sig) { siglongjmp(fault, sig); }

#ifdef JIT
#include <stdlib.h>
static const ecv_desc *jit_desc(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) perror(path), exit(1);
  fseek(f, 0, SEEK_END);
  static uint64_t size, base, link, none[1];
  size = ftell(f);
  rewind(f);
  uint8_t *b = malloc(size);
  if (fread(b, 1, size, f) != size) perror(path), exit(1);
  fclose(f);
  static ecv_desc d;
  d.name = "conform", d.base = &base, d.elf = b, d.elf_size = &size, d.link = &link, d.fun_vmas = none, d.nblocks = none;
  return &d;
}
#endif

int main(int argc, char **argv) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_fault;
  sigaction(SIGILL, &sa, NULL);
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGBUS, &sa, NULL);
#ifdef TRANSLATED
#ifdef JIT
  lib = ecv_load(jit_desc(argv[1]));
#else
  lib = ecv_load(&conform_desc);
#endif
  ecv_untranslated = note;
#endif
  static uint8_t in[131072] __attribute__((aligned(64))), out[768] __attribute__((aligned(16)));
  static uint8_t memory[131072];  // what memory tests read: the same for each, whatever the ones before stored
  for (int i = 0; i < 131072 / 8; i++) ((uint64_t *)memory)[i] = rnd();
  for (volatile int i = 0; i < (int)(sizeof tests / sizeof tests[0]); i++) {
    for (volatile int k = 0; k < NIN; k++) {
      memcpy(in, memory, sizeof in);
      fill(in, k);
      memset(out, 0, sizeof out);
      int sig = sigsetjmp(fault, 1);
      if (sig) {
        printf("%s %d signal%d\n", tests[i].w, k, sig);
        continue;
      }
      call(i, in, out);
#ifdef TRANSLATED
      if (untranslated) {  // the lifter and the interpreter lack it: reported apart from a difference
        untranslated = 0;
        printf("%s %d untranslated\n", tests[i].w, k);
        continue;
      }
#endif
      printf("%s %d ", tests[i].w, k);
      for (int j = 0; j < 768; j++) printf("%02x", out[j]);
      printf("\n");
    }
  }
  return 0;
}
