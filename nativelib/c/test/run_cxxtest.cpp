// Runs cxxtest.cpp's report from the translated libcxxtest.so and libc++_shared.so (nativelib/c/test/run.sh).
#include "ecv.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
ECV_DESC(cxx);
ECV_DESC(cxxtest);
}

// run copied: fibertest.cpp's co_copied, which must stop the program with a message.
// run bench: ns per call of ehtest.cpp's eh_spin, kind by kind.
int main(int argc, char **argv) {
  ecv_load(&cxx_desc);  // before its user
  ecv_lib *l = ecv_load(&cxxtest_desc);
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
