// Which instruction words (hexadecimal, one per line of stdin) rt/ecv_interp.inc can run: prints those it cannot.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <initializer_list>

#include "remill/Arch/AArch64/Runtime/State.h"
#include "ecv_interp.inc"

int main() {
  unsigned w;
  while (scanf("%x", &w) == 1)
    if (!ecv_interp(nullptr, w, true)) printf("%08x\n", w);
}
