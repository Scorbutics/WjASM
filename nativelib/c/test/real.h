// A real library called the same way on both sides: the arm64 .so itself (a static arm64 program that loads it,
// real_arm64.cpp) or its translation (real_translated.cpp).
#pragma once
#include <cstdint>
#include <initializer_list>

static inline uint64_t P(const void *p) { return (uint64_t) (uintptr_t) p; }
void real_load(const char *path);  // path: the .so, for the arm64 side
// Integer and pointer arguments x (at most 8), floating-point arguments v; the integer result, and *d the other.
uint64_t real_call(const char *name, std::initializer_list<uint64_t> x, std::initializer_list<double> v = {}, double *d = nullptr);
[[noreturn]] void real_exit(int code);
