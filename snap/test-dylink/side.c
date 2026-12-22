// A library loaded at run time (SIDE_MODULE): data of its own, deep recursion, and calls back into the
// program that loaded it (as JNI natives call back into the JVM), which may wait there.
#include <stdint.h>
extern void main_wait(int id);          // the program's: blocks until "go"
extern uint32_t main_value(uint32_t);   // the program's: a plain call back
static uint32_t side_table[256];        // the library's data (bss)
static uint32_t side_seed = 0x9e3779b9; // the library's data (initialised)
static void init(void) __attribute__((constructor));
static void init(void) { for (int i = 0; i < 256; i++) side_table[i] = side_seed * (uint32_t)(i + 1); }
uint64_t side_walk(int id, int depth, uint64_t acc) {
  volatile uint32_t frame[6];
  for (int i = 0; i < 6; i++) frame[i] = (uint32_t)(acc * 17 + i + depth);
  uint64_t here = acc * 2862933555777941757ull + (uint64_t)depth * 3037000493ull + main_value((uint32_t)depth);
  uint64_t below;
  if (depth == 0) { main_wait(id); below = here; } else below = side_walk(id, depth - 1, here);
  uint64_t sum = 0;
  for (int i = 0; i < 6; i++) sum += frame[i];
  return below ^ (sum + side_table[depth & 255] + here);
}
