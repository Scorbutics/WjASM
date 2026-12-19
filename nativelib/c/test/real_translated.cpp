// real.h over the translation: -DPREFIX=ecv_<library>.
#include "real.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ecv.h"
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#define DESC2(p) ECV_DESC(p); static const ecv_desc *const desc = &p##_desc
#define DESC(p) DESC2(p)
extern "C" {
DESC(PREFIX);
}
static ecv_lib *lib;

void real_load(const char *) { lib = ecv_load(desc); }
uint64_t real_call(const char *name, std::initializer_list<uint64_t> x, std::initializer_list<double> v, double *d) {
  uint64_t at = ecv_sym(lib, name), bits[8], r0 = 0;
  if (!at) printf("no %s\n", name), fflush(stdout), real_exit(1);
  memcpy(bits, v.begin(), 8 * v.size());
  uint64_t r = ecv_call(lib, at, x.begin(), (int) x.size(), bits, (int) v.size(), &r0);
  if (d) memcpy(d, &r0, 8);
  return r;
}
void real_exit(int code) {
#ifdef __EMSCRIPTEN__
  emscripten_force_exit(code);  // _Exit from a worker leaves Node running while others live
  __builtin_unreachable();
#else
  _Exit(code);
#endif
}
