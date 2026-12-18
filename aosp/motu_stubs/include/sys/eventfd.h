// motu wasm build: no eventfd in a page. libutils' Looper links; creating one fails (ENOSYS), loudly.
#pragma once
#include <errno.h>
#include <stdint.h>
#define EFD_CLOEXEC 02000000
#define EFD_NONBLOCK 04000
typedef uint64_t eventfd_t;
static inline int eventfd(unsigned int initval, int flags) { (void)initval; (void)flags; errno = ENOSYS; return -1; }
