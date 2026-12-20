// Runs cxxtest.cpp's report from the translated libcxxtest.so and libc++_shared.so (nativelib/c/test/run.sh).
#include "ecv.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef MODULES  // the folder with the libraries as modules of their own: PREFIX.wasm; PREFIX.so beside a module without its
                // ELF, PREFIX.cold.wasm beside one in two (tools/pieces.cpp); PREFIX.so alone for the JIT
static std::vector<uint8_t> *read_all(const std::string &path, bool must) {
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) {
    if (must) perror(path.c_str()), exit(1);
    return nullptr;
  }
  fseek(f, 0, SEEK_END);
  auto *bytes = new std::vector<uint8_t>(ftell(f));
  rewind(f);
  if (fread(bytes->data(), 1, bytes->size(), f) != bytes->size()) perror(path.c_str()), exit(1);
  fclose(f);
  return bytes;
}
static const ecv_desc *module_desc(const char *prefix) {
  const std::string at = std::string(MODULES "/") + prefix;
  auto *bytes = read_all(at + ".wasm", false), *so = read_all(at + ".so", false);
  if (!bytes) {  // PREFIX.so alone: no module, each function translated at its first call (rt/jit.inc)
    if (!so) fprintf(stderr, "%s: neither %s.wasm nor %s.so\n", MODULES, prefix, prefix), exit(1);
    static uint64_t none[1];
    auto *j = new ecv_desc{};
    j->name = prefix, j->base = new uint64_t(0), j->elf = so->data(), j->elf_size = new uint64_t(so->size()),
    j->link = new uint64_t(0), j->fun_vmas = none, j->fun_ptrs = nullptr, j->nblocks = none;
    return j;
  }
  FILE *cold = fopen((at + ".cold.wasm").c_str(), "rb");
  if (cold) fclose(cold);
  return ecv_module_load_with(bytes->data(), bytes->size(), prefix, so ? so->data() : nullptr, so ? so->size() : 0,
                              cold ? strdup((at + ".cold.wasm").c_str()) : nullptr);
}
#define DESC(p) module_desc(#p)
#else
extern "C" {
ECV_DESC(cxx);
ECV_DESC(cxxtest);
}
#define DESC(p) &p##_desc
#endif

// run copied: fibertest.cpp's co_copied, which must stop the program with a message.
// run bench: ns per call of ehtest.cpp's eh_spin, kind by kind.
int main(int argc, char **argv) {
  ecv_load(DESC(cxx));  // before its user
  ecv_lib *l = ecv_load(DESC(cxxtest));
  if (argc > 1 && !strcmp(argv[1], "copied")) {
    printf("co_copied: %d\n", (int) ecv_call(l, ecv_sym(l, "co_copied"), nullptr, 0, nullptr, 0, nullptr));
    return 0;
  }
  if (argc > 1) {
    const char *kinds[] = {"call of a function with a landing pad", "throw and catch, 1 frame", "throw and catch, 10 frames",
                           "setjmp", "setjmp and longjmp"};
    for (uint64_t k = 0; k < 5; k++) {
      uint64_t n = k == 0 || k == 3 ? 1000000 : 10000, a[2] = {k, n};
      auto t0 = std::chrono::steady_clock::now();
      uint64_t r = ecv_call(l, ecv_sym(l, "eh_spin"), a, 2, nullptr, 0, nullptr);
      double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / n;
      printf("%-40s %8.0f ns%s\n", kinds[k], ns, r == n ? "" : "  WRONG RESULT");
    }
    for (uint64_t n : {1000, 100000}) {
      auto t0 = std::chrono::steady_clock::now();
      uint64_t r = ecv_call(l, ecv_sym(l, "co_spin"), &n, 1, nullptr, 0, nullptr);
      double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / n;
      printf("%-40s %8.0f ns%s\n", "switch to a coroutine and back", ns, r == n ? "" : "  WRONG RESULT");
    }
    return 0;
  }
  std::vector<char> out(65536);
  uint64_t x[2] = {(uint64_t) (uintptr_t) out.data(), out.size()};
  uint64_t n = ecv_call(l, ecv_sym(l, "cxx_test"), x, 2, nullptr, 0, nullptr);
  ecv_call(l, ecv_sym(l, "take_std"), nullptr, 0, nullptr, 0, nullptr);
  fwrite(out.data(), 1, n, stdout);
  return 0;
}
