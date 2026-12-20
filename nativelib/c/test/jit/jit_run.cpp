// The JIT's test program (test/jit.sh): libjittest.so, translated while it runs (rt/jit.inc), or from its lifted module.
//   program.js LIB.so [MODULE.wasm] [ROUNDS]   the report on stdout; times and what the JIT did on stderr
#include "ecv.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" void ecv_jit_scan(const uint8_t *elf, size_t size, size_t counts[3], FILE *report);
extern "C" void ecv_jit_stats(size_t *functions, size_t *native, size_t *slow, size_t *bytes, double *ms);

static std::vector<uint8_t> *read_all(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) perror(path), exit(1);
  fseek(f, 0, SEEK_END);
  auto *b = new std::vector<uint8_t>(ftell(f));
  rewind(f);
  if (fread(b->data(), 1, b->size(), f) != b->size()) perror(path), exit(1);
  fclose(f);
  return b;
}

int main(int argc, char **argv) {
  if (argc < 2) return fprintf(stderr, "usage: program.js LIB.so [MODULE.wasm] [ROUNDS]\n"), 2;
  auto *so = read_all(argv[1]);
  if (getenv("JIT_SCAN")) {  // what the JIT would make of the library's code
    size_t c[3];
    ecv_jit_scan(so->data(), so->size(), c, stdout);
    const double all = c[0] + c[1] + c[2];
    printf("%s: %zu words: %.2f%% translated, %.2f%% to the interpreter, %.3f%% unknown\n", argv[1], c[0] + c[1] + c[2],
           100 * c[0] / all, 100 * c[1] / all, 100 * c[2] / all);
    return 0;
  }
  const bool lifted = argc > 2 && strcmp(argv[2], "-");
  const ecv_desc *d;
  if (lifted) {
    auto *m = read_all(argv[2]);
    d = ecv_module_load_with(m->data(), m->size(), "libjittest.so", so->data(), so->size(), nullptr);
  } else {  // no module: every function is translated at its first call
    static uint64_t base, size, link, none[1];
    size = so->size();
    auto *j = new ecv_desc{};
    j->name = "libjittest.so", j->base = &base, j->elf = so->data(), j->elf_size = &size, j->link = &link;
    j->fun_vmas = none, j->fun_ptrs = nullptr, j->nblocks = none;
    d = j;
  }
  ecv_lib *l = ecv_load(d);
  if (getenv("JIT_PROBE")) {  // every value the test mixes, op by op
    std::vector<uint64_t> v(65536);
    for (uint64_t op = 0; op < 16; op++) {
      uint64_t x[2] = {op, (uint64_t) (uintptr_t) v.data()};
      const uint64_t n = ecv_call(l, ecv_sym(l, "jit_record"), x, 2, nullptr, 0, nullptr);
      for (uint64_t i = 0; i < n; i++) printf("%llu %llu %016llx\n", (unsigned long long) op, (unsigned long long) i, (unsigned long long) v[i]);
    }
    return 0;
  }
  auto t0 = std::chrono::steady_clock::now();
  std::vector<char> out(8192);
  uint64_t x[2] = {(uint64_t) (uintptr_t) out.data(), out.size()};
  uint64_t n = ecv_call(l, ecv_sym(l, "jit_test"), x, 2, nullptr, 0, nullptr);
  fwrite(out.data(), 1, n, stdout);
  uint64_t rounds = 3;
  printf("bench %016llx\n", (unsigned long long) ecv_call(l, ecv_sym(l, "jit_bench"), &rounds, 1, nullptr, 0, nullptr));
  fflush(stdout);
  const double first = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  rounds = argc > 3 ? strtoull(argv[3], nullptr, 0) : 40;
  auto t1 = std::chrono::steady_clock::now();
  ecv_call(l, ecv_sym(l, "jit_bench"), &rounds, 1, nullptr, 0, nullptr);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
  fprintf(stderr, "%s: first run (test and 3 rounds) %.0f ms; %llu rounds %.0f ms, %.2f ms a round\n", lifted ? "lifted" : "jit",
          first, (unsigned long long) rounds, ms, ms / rounds);
  if (!lifted) {
    size_t fns, native, slow, bytes;
    double jms;
    ecv_jit_stats(&fns, &native, &slow, &bytes, &jms);
    fprintf(stderr, "jit: %zu functions, %zu instructions (%zu to the interpreter), %zu bytes of wasm, %.1f ms translating\n",
            fns, native + slow, slow, bytes, jms);
  }
  return 0;
}
