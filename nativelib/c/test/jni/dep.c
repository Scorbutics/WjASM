// libjnidep.so: needed by libjnitest.so, so loaded first.
#include <stdint.h>
static int ready;
__attribute__((constructor)) static void init(void) { ready = 41; }
int dep_ready(void) { return ready + 1; }
int64_t dep_call(int64_t (*f)(int64_t), int64_t v) { return f(v) + 1; }  // a call into the library that calls it
