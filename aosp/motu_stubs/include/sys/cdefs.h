// motu wasm build: the glibc/bionic <sys/cdefs.h> macros AOSP code uses; musl (emscripten) has none.
#pragma once
#ifdef __cplusplus
#define __BEGIN_DECLS extern "C" {
#define __END_DECLS }
#else
#define __BEGIN_DECLS
#define __END_DECLS
#endif
#ifndef __predict_true
#define __predict_true(e) __builtin_expect(!!(e), 1)
#define __predict_false(e) __builtin_expect(!!(e), 0)
#endif
#ifndef __unused
#define __unused __attribute__((__unused__))
#endif
#ifndef __printflike
#define __printflike(x, y) __attribute__((__format__(printf, x, y)))
#endif
#ifndef __INTRODUCED_IN
#define __INTRODUCED_IN(x)
#endif
#ifndef __attribute_pure__
#define __attribute_pure__ __attribute__((__pure__))
#endif
#ifndef __BIONIC_AVAILABILITY_GUARD
#define __BIONIC_AVAILABILITY_GUARD(x) 1
#endif
#ifndef __wur
#define __wur __attribute__((__warn_unused_result__))
#endif
#define __P(protos) protos
#define __CONCAT(x, y) x##y
#define __STRING(x) #x
