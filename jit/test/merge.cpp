// wjit_merge_modules against translate_all's modules ([u32 length][module] records, jit/test/check.sh):
// groups of <size>, at table indices with gaps, written in the same form with their count and indices.
//   merge <modules.bin> <size> <out>
#include "../jit_module.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
int main(int argc, char** argv) {
  FILE* f = fopen(argv[1], "rb");
  int size = atoi(argv[2]);
  FILE* o = fopen(argv[3], "wb");
  if (argc < 4 || !f || !o) return 2;
  std::vector<std::vector<uint8_t>> mods;
  int groups = 0, total = 0, index = 5;
  auto flush = [&] {
    if (mods.empty()) return true;
    std::vector<const uint8_t*> p; std::vector<int> lens, at;
    for (auto& m : mods) { p.push_back(m.data()); lens.push_back((int) m.size()); at.push_back(index); index += total % 97 == 0 ? 3 : 1; total++; }
    int len = 0;
    uint8_t* r = wjit_merge_modules(p.data(), lens.data(), at.data(), (int) p.size(), &len);
    if (!r) { printf("group %d not merged\n", groups); return false; }
    uint32_t h[2] = {(uint32_t) len, (uint32_t) at.size()};
    fwrite(h, 4, 2, o); fwrite(at.data(), 4, at.size(), o); fwrite(r, 1, (size_t) len, o);
    free(r); groups++; mods.clear();
    return true;
  };
  uint32_t n;
  while (fread(&n, 4, 1, f) == 1) {
    std::vector<uint8_t> m(n);
    if (fread(m.data(), 1, n, f) != n) return 2;
    mods.push_back(m);
    if ((int) mods.size() == size && !flush()) return 1;
  }
  if (!flush()) return 1;
  // A module that is not one of ours is refused, not copied.
  uint8_t bad[12] = {0, 0x61, 0x73, 0x6d, 1, 0, 0, 0, 11, 2, 0, 0}; const uint8_t* bp = bad; int bl = 12, bi = 1, len;
  if (wjit_merge_modules(&bp, &bl, &bi, 1, &len)) { printf("a foreign module was merged\n"); return 1; }
  printf("%d modules in %d groups\n", total, groups);
  fclose(o);
}
