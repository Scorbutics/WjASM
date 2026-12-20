// Option C: bionic as the translated libraries see it, answered by the host's libc (wasm32 musl in
// java.wasm, glibc in the x86_64 test builds). Included by ecv_rt.cpp after call_host.
//
// A function can be passed through (LIBC, LIBCE) only when its parameters mean the same on both sides.
// What differs, from nativelib/c/abi/layout.py (abi_arm64.h holds the guest's numbers):
//   - errno values, open() flags, sysconf()/pathconf() names, locale masks: translated;
//   - long, size_t and pointers inside structures or behind pointers are 8 bytes: copied field by field;
//   - varargs: AAPCS64 registers and va_list, read here (printf and scanf are driven conversion by conversion);
//   - long double is binary128 in V0 (as on wasm32; x86_64 hosts convert).
// pthread objects live in the guest's own storage, which is at least as large as the host's.
#include "abi_arm64.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <pthread.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#ifdef __EMSCRIPTEN__
#  include <emscripten/threading.h>
#else
#  include <sys/syscall.h>
#endif

#include <atomic>

static_assert(sizeof(pthread_mutex_t) <= A64_SIZEOF_PTHREAD_MUTEX_T);
static_assert(sizeof(pthread_cond_t) <= A64_SIZEOF_PTHREAD_COND_T);
static_assert(sizeof(pthread_rwlock_t) <= A64_SIZEOF_PTHREAD_RWLOCK_T);
static_assert(sizeof(pthread_mutexattr_t) <= A64_SIZEOF_PTHREAD_MUTEXATTR_T);
static_assert(sizeof(struct dirent) == A64_SIZEOF_STRUCT_DIRENT && offsetof(struct dirent, d_name) == A64_OFF_dirent_d_name);
static_assert(sizeof(time_t) == 8 && sizeof(off_t) == 8 && sizeof(wchar_t) == 4);

static uint64_t guest(const void *p) { return (uint64_t) (uintptr_t) p; }

// ---- errno ----

#define ERRNOS(E) \
  E(EPERM) E(ENOENT) E(ESRCH) E(EINTR) E(EIO) E(ENXIO) E(E2BIG) E(ENOEXEC) E(EBADF) E(ECHILD) E(EAGAIN) E(ENOMEM) \
  E(EACCES) E(EFAULT) E(EBUSY) E(EEXIST) E(EXDEV) E(ENODEV) E(ENOTDIR) E(EISDIR) E(EINVAL) E(ENFILE) E(EMFILE) \
  E(ENOTTY) E(ETXTBSY) E(EFBIG) E(ENOSPC) E(ESPIPE) E(EROFS) E(EMLINK) E(EPIPE) E(EDOM) E(ERANGE) E(EDEADLK) \
  E(ENAMETOOLONG) E(ENOLCK) E(ENOSYS) E(ENOTEMPTY) E(ELOOP) E(ENOMSG) E(EIDRM) E(ENOLINK) E(EPROTO) E(EMULTIHOP) \
  E(EBADMSG) E(EOVERFLOW) E(EILSEQ) E(ENOTSOCK) E(EDESTADDRREQ) E(EMSGSIZE) E(EPROTOTYPE) E(ENOPROTOOPT) \
  E(EPROTONOSUPPORT) E(ENOTSUP) E(EAFNOSUPPORT) E(EADDRINUSE) E(EADDRNOTAVAIL) E(ENETDOWN) E(ENETUNREACH) \
  E(ENETRESET) E(ECONNABORTED) E(ECONNRESET) E(ENOBUFS) E(EISCONN) E(ENOTCONN) E(ETIMEDOUT) E(ECONNREFUSED) \
  E(EHOSTUNREACH) E(EALREADY) E(EINPROGRESS) E(ESTALE) E(EDQUOT) E(ECANCELED) E(EOWNERDEAD) E(ENOTRECOVERABLE)
struct ErrnoPair {
  int host, guest;
};
static const ErrnoPair errnos[] = {
#define E(x) {x, A64_##x},
    ERRNOS(E)
#undef E
};
static int errno_to_guest(int h) {
  if (h <= 0) return h;
  for (auto &p : errnos)
    if (p.host == h) return p.guest;
  return A64_EIO;
}
static int errno_to_host(int g) {
  if (g <= 0) return g;
  for (auto &p : errnos)
    if (p.guest == g) return p.host;
  return EIO;
}
static int *g_errno() { return &thread()->err; }
static long fail(int host_errno) {
  errno = host_errno;
  return -1;
}

// Around a host function that sets errno: the guest sees a change translated, and no change otherwise.
struct ErrnoScope {
  Thread *t = thread();
  ErrnoScope() { errno = 0; }
  ~ErrnoScope() {
    if (errno) t->err = errno_to_guest(errno);
  }
};
#define LIBC(name, ...) add_thunk(name, [](State *st) { call_host(st, __VA_ARGS__); })
#define LIBCR(name, fn) add_thunk(name, fn)  // works on the State itself
#define LIBCE(name, ...) \
  add_thunk(name, [](State *st) { \
    ErrnoScope e; \
    call_host(st, __VA_ARGS__); \
  })
// The pthread functions return an errno value.
#define LIBCP(name, ...) \
  add_thunk(name, [](State *st) { \
    call_host(st, __VA_ARGS__); \
    st->gpr.x0.qword = (uint64_t) (int64_t) errno_to_guest((int) st->gpr.x0.qword); \
  })

// ---- variadic arguments ----

struct GuestVaList {
  uint64_t stack, gr_top, vr_top;
  int32_t gr_offs, vr_offs;
};
static_assert(sizeof(GuestVaList) == 32);

// The arguments after a variadic function's named ones: from its registers and stack, or from a va_list
// (passed by reference; a copy is consumed, as the callee may).
struct VarArgs {
  Unpack *u = nullptr;
  GuestVaList va{};
  explicit VarArgs(Unpack &unpack) : u(&unpack) {}
  explicit VarArgs(uint64_t list) { memcpy(&va, (void *) (uintptr_t) list, sizeof(va)); }
  uint64_t next_int() {
    if (u) return u->next_x();
    if (va.gr_offs < 0) {
      uint64_t p = va.gr_top + (int64_t) va.gr_offs;
      va.gr_offs += 8;
      return *(uint64_t *) (uintptr_t) p;
    }
    uint64_t p = va.stack;
    va.stack += 8;
    return *(uint64_t *) (uintptr_t) p;
  }
  double next_double() {
    if (u) return u->get<double>();
    double d;
    if (va.vr_offs < 0) {
      memcpy(&d, (void *) (uintptr_t) (va.vr_top + (int64_t) va.vr_offs), 8);
      va.vr_offs += 16;
    } else {
      memcpy(&d, (void *) (uintptr_t) va.stack, 8);
      va.stack += 8;
    }
    return d;
  }
  long double next_long_double() {
    if (u) return u->get<long double>();
    if (va.vr_offs < 0) {
      long double d = ld_from_guest((void *) (uintptr_t) (va.vr_top + (int64_t) va.vr_offs));
      va.vr_offs += 16;
      return d;
    }
    va.stack = (va.stack + 15) & ~15ULL;
    long double d = ld_from_guest((void *) (uintptr_t) va.stack);
    va.stack += 16;
    return d;
  }
};

// ---- printf ----

struct Conv {
  std::string literal;  // text before the conversion
  std::string flags;
  int width = -1, prec = -1;          // literal values
  int width_arg = -1, prec_arg = -1;  // or the argument holding them
  int arg = -1;
  char len[3] = {0};
  char conv = 0;  // 0: only the literal
};

static void utf8_put(std::string &out, uint32_t c) {
  if (c < 0x80) {
    out += (char) c;
  } else if (c < 0x800) {
    out += (char) (0xc0 | c >> 6);
    out += (char) (0x80 | (c & 63));
  } else if (c < 0x10000) {
    out += (char) (0xe0 | c >> 12);
    out += (char) (0x80 | ((c >> 6) & 63));
    out += (char) (0x80 | (c & 63));
  } else {
    out += (char) (0xf0 | c >> 18);
    out += (char) (0x80 | ((c >> 12) & 63));
    out += (char) (0x80 | ((c >> 6) & 63));
    out += (char) (0x80 | (c & 63));
  }
}

static std::vector<Conv> parse_format(const char *f) {
  std::vector<Conv> cs;
  int next = 0;
  auto number = [&](int &n) {
    n = 0;
    while (*f >= '0' && *f <= '9') n = n * 10 + (*f++ - '0');
  };
  // "*" or "*N$": the index of the argument.
  auto star = [&]() {
    f++;
    const char *save = f;
    int n;
    number(n);
    if (*f == '$' && f != save) {
      f++;
      return n - 1;
    }
    f = save;
    return next++;
  };
  while (*f) {
    Conv c;
    while (*f && *f != '%') c.literal += *f++;
    if (!*f) {
      cs.push_back(c);
      break;
    }
    f++;
    if (*f == '%') {
      c.literal += *f++;
      cs.push_back(c);
      continue;
    }
    const char *save = f;
    int pos;
    number(pos);
    if (*f == '$' && f != save) {
      f++;
      c.arg = pos - 1;
    } else {
      f = save;
    }
    while (*f && strchr("-+ #0'", *f)) c.flags += *f++;
    if (*f == '*') c.width_arg = star();
    else if (*f >= '0' && *f <= '9') number(c.width);
    if (*f == '.') {
      f++;
      if (*f == '*') c.prec_arg = star();
      else number(c.prec);
    }
    for (int i = 0; i < 2 && *f && strchr("hlqjztL", *f); i++) c.len[i] = *f++;
    if (!*f) die("printf: incomplete conversion");
    c.conv = *f++;
    if (c.conv == 'C' || c.conv == 'S') {
      c.conv = c.conv == 'C' ? 'c' : 's';
      strcpy(c.len, "l");
    }
    if (c.arg < 0 && c.conv != 'm') c.arg = next++;
    cs.push_back(c);
  }
  return cs;
}

template <typename... A>
static void append_host(std::string &out, const std::string &spec, A... a) {
  char small[256];
  int n = snprintf(small, sizeof(small), spec.c_str(), a...);
  if (n < 0) return;
  if ((size_t) n < sizeof(small)) {
    out.append(small, n);
    return;
  }
  std::vector<char> big(n + 1);
  snprintf(big.data(), big.size(), spec.c_str(), a...);
  out.append(big.data(), n);
}

static std::string format(const char *f, VarArgs &va) {
  struct Value {
    enum { None, Int, Double, LongDouble } kind = None;
    uint64_t i = 0;
    double d = 0;
    long double ld = 0;
  };
  auto cs = parse_format(f);
  std::vector<Value> vs;
  auto want = [&](int i, decltype(Value::kind) k) {
    if (i < 0) return;
    if ((size_t) i >= vs.size()) vs.resize(i + 1);
    vs[i].kind = k;
  };
  for (auto &c : cs) {
    if (!c.conv) continue;
    want(c.width_arg, Value::Int);
    want(c.prec_arg, Value::Int);
    want(c.arg, !strchr("aAeEfFgG", c.conv) ? Value::Int : c.len[0] == 'L' ? Value::LongDouble : Value::Double);
  }
  for (auto &v : vs) {
    if (v.kind == Value::Double) v.d = va.next_double();
    else if (v.kind == Value::LongDouble) v.ld = va.next_long_double();
    else v.i = va.next_int();
  }
  std::string out;
  for (auto &c : cs) {
    out += c.literal;
    if (!c.conv) continue;
    int width = c.width_arg >= 0 ? (int) vs[c.width_arg].i : c.width;
    int prec = c.prec_arg >= 0 ? (int) vs[c.prec_arg].i : c.prec;
    std::string spec = "%" + c.flags;
    if (c.width_arg >= 0 && width < 0) {
      spec += '-';
      width = -width;
    }
    if (width >= 0) spec += std::to_string(width);
    if (prec >= 0 && c.conv != 'c' && c.conv != 'p') spec += "." + std::to_string(prec);
    const std::string len = c.len;
    const uint64_t v = c.arg >= 0 ? vs[c.arg].i : 0;
    switch (c.conv) {
      case 'd':
      case 'i': {
        long long x = len == "hh" ? (int8_t) v : len == "h" ? (int16_t) v : len.empty() ? (int32_t) v : (int64_t) v;
        append_host(out, spec + "lld", x);
        break;
      }
      case 'u':
      case 'x':
      case 'X':
      case 'o': {
        unsigned long long x =
            len == "hh" ? (uint8_t) v : len == "h" ? (uint16_t) v : len.empty() ? (uint32_t) v : v;
        append_host(out, spec + "ll" + c.conv, x);
        break;
      }
      case 'p':  // bionic: always 0x and the value
        append_host(out, "%" + c.flags + (width >= 0 ? std::to_string(width) : "") + "s",
                    [&, b = std::string()]() mutable {
                      char t[32];
                      snprintf(t, sizeof(t), "0x%llx", (unsigned long long) v);
                      static thread_local char keep[32];
                      return (const char *) strcpy(keep, t);
                    }());
        break;
      case 'c':
        if (len == "l") {
          std::string u;
          utf8_put(u, (uint32_t) v);
          append_host(out, spec + "s", u.c_str());
        } else {
          append_host(out, spec + "c", (int) v);
        }
        break;
      case 's': {
        const char *p = (const char *) (uintptr_t) v;
        std::string u;
        if (!p) {
          p = "(null)";
        } else if (len == "l") {
          for (auto *w = (const uint32_t *) (uintptr_t) v; *w; w++) {
            std::string one;
            utf8_put(one, *w);
            if (prec >= 0 && u.size() + one.size() > (size_t) prec) break;
            u += one;
          }
          p = u.c_str();
        }
        append_host(out, spec + "s", p);
        break;
      }
      case 'm': append_host(out, spec + "s", (const char *) strerror(errno_to_host(thread()->err))); break;
      case 'a':
      case 'A':
      case 'e':
      case 'E':
      case 'f':
      case 'F':
      case 'g':
      case 'G':
        if (c.len[0] == 'L') append_host(out, spec + "L" + c.conv, vs[c.arg].ld);
        else append_host(out, spec + c.conv, vs[c.arg].d);
        break;
      case 'n': die("guest printf: %%n (bionic aborts on it too)");
      default: die("guest printf: conversion %%%c is not supported", c.conv);
    }
  }
  return out;
}

static int copy_out(const std::string &s, char *d, uint64_t n) {
  if (n) {
    size_t k = std::min<uint64_t>(s.size(), n - 1);
    memcpy(d, s.data(), k);
    d[k] = 0;
  }
  return (int) s.size();
}
static int write_out(const std::string &s, FILE *f) {
  return fwrite(s.data(), 1, s.size(), f) == s.size() ? (int) s.size() : -1;
}
static int alloc_out(const std::string &s, uint64_t *out) {
  char *p = (char *) malloc(s.size() + 1);
  *out = guest(p);
  if (!p) return -1;
  memcpy(p, s.c_str(), s.size() + 1);
  return (int) s.size();
}

static uint32_t utf8_next(const uint8_t *&p) {  // valid input (format() makes it)
  uint32_t c = *p++;
  int n = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
  if (n) c &= 0x3f >> n;
  while (n-- && (*p & 0xc0) == 0x80) c = c << 6 | (*p++ & 63);
  return c;
}
static int wide_out(const uint32_t *wf, VarArgs va, uint32_t *d, uint64_t n) {
  std::string f;
  for (; *wf; wf++) utf8_put(f, *wf);
  std::string s = format(f.c_str(), va);
  s += '\0';
  uint64_t k = 0;
  for (auto *p = (const uint8_t *) s.data(); k < n; k++)
    if (!(d[k] = utf8_next(p))) return (int) k;
  if (n) d[n - 1] = 0;
  return -1;  // unlike snprintf: too long is an error
}

// ---- scanf ----

// The arguments are all pointers: the format is rewritten for the host's sizes (the guest's long, size_t,
// ptrdiff_t and intmax_t are 8 bytes) and the host's scanf writes through them.
static int scan(VarArgs va, const char *f, const std::function<int(const char *, void **)> &host) {
  std::string out;
  void *p[32] = {};
  int n = 0;
#ifndef __EMSCRIPTEN__
  std::vector<std::pair<int, void *>> lds;  // long doubles to convert: argument index, guest address
  std::vector<long double> tmp(32);
#endif
  while (*f) {
    if (*f != '%') {
      out += *f++;
      continue;
    }
    out += *f++;
    if (*f == '%') {
      out += *f++;
      continue;
    }
    bool store = true;
    if (*f == '*') store = false, out += *f++;
    while (*f >= '0' && *f <= '9') out += *f++;
    if (*f == '$') die("guest scanf: positional arguments are not supported");
    if (*f == 'm') out += *f++, die("guest scanf: %%m is not supported");
    std::string len;
    while (*f && strchr("hlqjztL", *f)) len += *f++;
    char c = *f++;
    bool wide64 = len == "l" || len == "ll" || len == "q" || len == "j" || len == "z" || len == "t";
    if (strchr("diouxXn", c)) out += wide64 ? "ll" : len;
    else if (c == 'p') out += "ll", c = 'x';
    else out += len;
    out += c;
    if (c == '[') {
      if (*f == '^') out += *f++;
      if (*f == ']') out += *f++;
      while (*f && *f != ']') out += *f++;
      if (*f) out += *f++;
    }
    if (!store) continue;
    if (n == 32) die("guest scanf: more than 32 arguments");
    p[n] = (void *) (uintptr_t) va.next_int();
#ifndef __EMSCRIPTEN__
    if (len == "L" && strchr("aAeEfFgG", c)) {
      lds.push_back({n, p[n]});
      p[n] = &tmp[n];
    }
#endif
    n++;
  }
  int r = host(out.c_str(), p);
#ifndef __EMSCRIPTEN__
  for (auto &l : lds) ld_to_guest(l.second, tmp[l.first]);
#endif
  return r;
}
#define P32(p) \
  p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15], p[16], \
      p[17], p[18], p[19], p[20], p[21], p[22], p[23], p[24], p[25], p[26], p[27], p[28], p[29], p[30], p[31]
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
#pragma clang diagnostic ignored "-Wformat-security"
static int scan_string(const char *s, const char *f, VarArgs va) {
  return scan(va, f, [&](const char *hf, void **p) { return sscanf(s, hf, P32(p)); });
}
static int scan_file(FILE *s, const char *f, VarArgs va) {
  return scan(va, f, [&](const char *hf, void **p) { return fscanf(s, hf, P32(p)); });
}
#pragma clang diagnostic pop

// A variadic thunk: BODY sees `u` (take the named arguments with u.get<T>(), in order) and returns an int.
#define VARIADIC(name, ...) \
  add_thunk(name, [](State *st) { \
    Unpack u{st}; \
    int r_ = [&]() -> int __VA_ARGS__(); \
    put<int>(st, r_); \
  })

// ---- numbers ----

// char **end is an 8-byte guest pointer.
template <auto F, typename R, typename C>
static R conv_int(const C *s, uint64_t *end, int base) {
  C *e = nullptr;
  R r = (R) F(s, &e, base);
  if (end) *end = guest(e);
  return r;
}
template <auto F, typename R, typename C>
static R conv_float(const C *s, uint64_t *end) {
  C *e = nullptr;
  R r = F(s, &e);
  if (end) *end = guest(e);
  return r;
}
template <auto F, typename R, typename C>
static R conv_int_l(const C *s, uint64_t *end, int base, void *) { return conv_int<F, R, C>(s, end, base); }
template <auto F, typename R, typename C>
static R conv_float_l(const C *s, uint64_t *end, void *) { return conv_float<F, R, C>(s, end); }

static void init_numbers() {
  typedef int64_t I;
  typedef uint64_t U;
  // The guest's long is long long: strtol is the host's strtoll.
  LIBCE("strtol", (conv_int<strtoll, I, char>));
  LIBCE("strtoll", (conv_int<strtoll, I, char>));
  LIBCE("strtoimax", (conv_int<strtoll, I, char>));
  LIBCE("strtoul", (conv_int<strtoull, U, char>));
  LIBCE("strtoull", (conv_int<strtoull, U, char>));
  LIBCE("strtoumax", (conv_int<strtoull, U, char>));
  LIBCE("strtoll_l", (conv_int_l<strtoll, I, char>));
  LIBCE("strtoull_l", (conv_int_l<strtoull, U, char>));
  LIBCE("strtof", (conv_float<strtof, float, char>));
  LIBCE("strtod", (conv_float<strtod, double, char>));
  LIBCE("strtold", (conv_float<strtold, long double, char>));
  LIBCE("strtold_l", (conv_float_l<strtold, long double, char>));
  LIBCE("wcstol", (conv_int<wcstoll, I, wchar_t>));
  LIBCE("wcstoll", (conv_int<wcstoll, I, wchar_t>));
  LIBCE("wcstoul", (conv_int<wcstoull, U, wchar_t>));
  LIBCE("wcstoull", (conv_int<wcstoull, U, wchar_t>));
  LIBCE("wcstof", (conv_float<wcstof, float, wchar_t>));
  LIBCE("wcstod", (conv_float<wcstod, double, wchar_t>));
  LIBCE("wcstold", (conv_float<wcstold, long double, wchar_t>));
  LIBC("atoi", (int (*)(const char *)) atoi);
  LIBC("atol", (long long (*)(const char *)) atoll);
  LIBC("atoll", (long long (*)(const char *)) atoll);
  LIBC("atof", (double (*)(const char *)) atof);
}

// ---- stdio ----

// The guest's stdin/stdout/stderr: &__sF[i] (bionic's 152-byte FILE), and the variables of API 23 and later.
static uint64_t guest_sF[3 * 152 / 8];
static uint64_t guest_std[3];
static int std_index(uint64_t f) {  // 0 to 2, or -1: another FILE
  uint64_t i = f - guest(guest_sF);
  return i >= sizeof(guest_sF) ? -1 : (int) (i / 152);
}

// Descriptors 0, 1 and 2 are shared with the host program, here the JVM. On Android a library may point 1 and 2 at
// itself without taking Java's output, which goes to the log; so from the moment it does, the guest's 0 to 2 are host
// descriptors of their own, and the host's stay as they are. (A closed one is not given out again by open.)
static std::atomic<int> std_fd[3] = {0, 1, 2};  // -1: closed
static std::atomic<FILE *> std_file[3];         // of its own descriptor
static int std_own[3] = {-1, -1, -1}, std_mode[3] = {-1, -1, _IONBF};
LASTING static std::mutex std_lock;
static int host_fd(int fd) { return (unsigned) fd < 3 ? std_fd[fd].load() : fd; }
static FILE *host_std(int i) {
  if (FILE *f = std_file[i]) return f;
  return i == 0 ? stdin : i == 1 ? stdout : stderr;
}
static FILE *host_file(uint64_t f) {
  int i = std_index(f);
  return i < 0 ? (FILE *) (uintptr_t) f : host_std(i);
}
static int std_point(int i, int host) {  // the guest's i now names what the host's descriptor does
  std::lock_guard<std::mutex> l(std_lock);
  if (std_own[i] >= 0) {
    if (dup2(host, std_own[i]) < 0) return -1;
  } else {
    int own = fcntl(host, F_DUPFD, 512);  // out of the way of the guest's own numbers
    if (own < 0) return -1;
    FILE *f = fdopen(own, i ? "w" : "r");
    if (!f) return -1;
    if (std_mode[i] >= 0) setvbuf(f, nullptr, std_mode[i], BUFSIZ);
    std_own[i] = own, std_file[i] = f;
  }
  std_fd[i] = std_own[i];
  return i;
}
static int g_close(int fd) {
  if ((unsigned) fd >= 3) return close(fd);
  if (std_fd[fd] < 0) return (int) fail(EBADF);
  int null = open("/dev/null", O_RDWR);  // what it named is let go; its FILE stays usable
  if (null < 0) return -1;
  int r = std_point(fd, null);
  close(null);
  if (r >= 0) std_fd[fd] = -1;
  return r < 0 ? r : 0;
}
static int g_dup2(int from, int to, int flags) {
  int host = host_fd(from);
  if ((unsigned) to >= 3) return flags ? dup3(host, to, flags) : dup2(host, to);
  if (fcntl(host, F_GETFD) < 0) return -1;
  return from == to ? to : std_point(to, host);
}
static int g_fileno(uint64_t f) {
  int i = std_index(f);
  return i < 0 ? fileno(host_file(f)) : i;
}
static int g_fclose(uint64_t f) {
  int i = std_index(f);
  if (i < 0) return fclose(host_file(f));
  fflush(host_std(i));
  return g_close(i);
}
static int g_setvbuf(uint64_t f, char *b, int mode, size_t n) {
  int i = std_index(f);
  if (i >= 0) std_mode[i] = mode;
  if (i >= 0 && !std_file[i]) return 0;  // the host's own keep their buffers
  return setvbuf(host_file(f), b, mode, n);
}
static uint64_t g_freopen(const char *path, const char *mode, uint64_t f) {
  int i = std_index(f);
  if (i < 0) return (uint64_t) (uintptr_t) freopen(path, mode, host_file(f));
  fflush(host_std(i));
  if (!path) return f;
  FILE *n = fopen(path, mode);
  int r = n ? std_point(i, fileno(n)) : -1;
  if (n) fclose(n);
  return r < 0 ? 0 : f;
}
// A host function whose first argument is a descriptor of the guest's.
template <typename T, T F> struct FdFirstOf;
template <typename R, typename... A, R (*F)(int, A...)> struct FdFirstOf<R (*)(int, A...), F> {
  static R call(Fd fd, A... a) { return F(fd.n, a...); }
};
#define FD1(...) (FdFirstOf<decltype(__VA_ARGS__), (__VA_ARGS__)>::call)

static int64_t g_ftell(FILE *f) { return ftello(f); }
static int g_fseek(FILE *f, int64_t o, int w) { return fseeko(f, o, w); }
static int g_puts(const char *s) { return fputs(s, host_std(1)) < 0 || fputc('\n', host_std(1)) < 0 ? EOF : 1; }
static int g_log_write(int prio, const char *tag, const char *msg) {
  say_line(prio, ("[" + std::string(tag ? tag : "") + "] " + (msg ? msg : "")).c_str());
  return 1;  // as Android's: callers take anything else for a failure
}
static void g_assert2(const char *file, int line, const char *fn, const char *msg) {
  die("guest assertion failed: %s:%d: %s: %s", file, line, fn, msg);
}
static void g_set_abort_message(const char *m) { say("guest abort message: %s", m ? m : ""); }

static void init_stdio() {
  for (int i = 0; i < 3; i++) guest_std[i] = guest(guest_sF) + 152 * i;
  data_syms["__sF"] = guest(guest_sF);
  data_syms["stdin"] = guest(&guest_std[0]);
  data_syms["stdout"] = guest(&guest_std[1]);
  data_syms["stderr"] = guest(&guest_std[2]);

  VARIADIC("snprintf", {
    char *d = u.get<char *>();
    uint64_t n = u.get<uint64_t>();
    const char *f = u.get<const char *>();
    VarArgs va(u);
    return copy_out(format(f, va), d, n);
  });
  VARIADIC("vsnprintf", {
    char *d = u.get<char *>();
    uint64_t n = u.get<uint64_t>();
    const char *f = u.get<const char *>();
    VarArgs va(u.get<uint64_t>());
    return copy_out(format(f, va), d, n);
  });
  VARIADIC("sprintf", {
    char *d = u.get<char *>();
    const char *f = u.get<const char *>();
    VarArgs va(u);
    return copy_out(format(f, va), d, UINT64_MAX);
  });
  VARIADIC("vsprintf", {
    char *d = u.get<char *>();
    const char *f = u.get<const char *>();
    VarArgs va(u.get<uint64_t>());
    return copy_out(format(f, va), d, UINT64_MAX);
  });
  VARIADIC("__vsnprintf_chk", {
    char *d = u.get<char *>();
    uint64_t n = u.get<uint64_t>();
    u.get<int>();
    if (n > u.get<uint64_t>()) die("guest __vsnprintf_chk overflow");
    const char *f = u.get<const char *>();
    VarArgs va(u.get<uint64_t>());
    return copy_out(format(f, va), d, n);
  });
  VARIADIC("__vsprintf_chk", {
    char *d = u.get<char *>();
    u.get<int>();
    uint64_t dn = u.get<uint64_t>();
    const char *f = u.get<const char *>();
    VarArgs va(u.get<uint64_t>());
    std::string s = format(f, va);
    if (s.size() >= dn) die("guest __vsprintf_chk overflow");
    return copy_out(s, d, UINT64_MAX);
  });
  VARIADIC("printf", {
    const char *f = u.get<const char *>();
    VarArgs va(u);
    return write_out(format(f, va), host_std(1));
  });
  VARIADIC("vprintf", {
    const char *f = u.get<const char *>();
    VarArgs va(u.get<uint64_t>());
    return write_out(format(f, va), host_std(1));
  });
  VARIADIC("fprintf", {
    FILE *o = u.get<FILE *>();
    const char *f = u.get<const char *>();
    VarArgs va(u);
    return write_out(format(f, va), o);
  });
  VARIADIC("vfprintf", {
    FILE *o = u.get<FILE *>();
    const char *f = u.get<const char *>();
    VarArgs va(u.get<uint64_t>());
    return write_out(format(f, va), o);
  });
  VARIADIC("asprintf", {
    auto *o = u.get<uint64_t *>();
    const char *f = u.get<const char *>();
    VarArgs va(u);
    return alloc_out(format(f, va), o);
  });
  VARIADIC("vasprintf", {
    auto *o = u.get<uint64_t *>();
    const char *f = u.get<const char *>();
    VarArgs va(u.get<uint64_t>());
    return alloc_out(format(f, va), o);
  });
  VARIADIC("swprintf", {
    auto *d = u.get<uint32_t *>();
    uint64_t n = u.get<uint64_t>();
    auto *f = u.get<const uint32_t *>();
    return wide_out(f, VarArgs(u), d, n);
  });
  VARIADIC("vswprintf", {
    auto *d = u.get<uint32_t *>();
    uint64_t n = u.get<uint64_t>();
    auto *f = u.get<const uint32_t *>();
    return wide_out(f, VarArgs(u.get<uint64_t>()), d, n);
  });
  VARIADIC("sscanf", {
    const char *s = u.get<const char *>();
    const char *f = u.get<const char *>();
    return scan_string(s, f, VarArgs(u));
  });
  VARIADIC("vsscanf", {
    const char *s = u.get<const char *>();
    const char *f = u.get<const char *>();
    return scan_string(s, f, VarArgs(u.get<uint64_t>()));
  });
  VARIADIC("fscanf", {
    FILE *s = u.get<FILE *>();
    const char *f = u.get<const char *>();
    return scan_file(s, f, VarArgs(u));
  });
  VARIADIC("__android_log_print", {
    int prio = u.get<int>();
    const char *tag = u.get<const char *>();
    const char *f = u.get<const char *>();
    VarArgs va(u);
    return g_log_write(prio, tag, format(f, va).c_str());
  });
  VARIADIC("__android_log_vprint", {
    int prio = u.get<int>();
    const char *tag = u.get<const char *>();
    const char *f = u.get<const char *>();
    VarArgs va(u.get<uint64_t>());
    return g_log_write(prio, tag, format(f, va).c_str());
  });
  VARIADIC("syslog", {
    int prio = u.get<int>();
    const char *f = u.get<const char *>();
    VarArgs va(u);
    return g_log_write(prio, "syslog", format(f, va).c_str());
  });
  LIBC("__android_log_write", g_log_write);
  LIBC("openlog", +[](const char *, int, int) {});
  LIBC("closelog", +[]() {});
  LIBC("__assert2", g_assert2);
  LIBC("android_set_abort_message", g_set_abort_message);

  LIBCE("fopen", (FILE * (*) (const char *, const char *) ) fopen);
  LIBCE("fdopen", FD1((FILE * (*) (int, const char *) ) fdopen));
  LIBCE("fclose", g_fclose);
  LIBCE("fflush", +[](uint64_t f) { return fflush(f ? host_file(f) : nullptr); });
  LIBCE("fread", (size_t(*)(void *, size_t, size_t, FILE *)) fread);
  LIBCE("fwrite", (size_t(*)(const void *, size_t, size_t, FILE *)) fwrite);
  LIBCE("fgets", (char *(*) (char *, int, FILE *) ) fgets);
  LIBCE("fputs", (int (*)(const char *, FILE *)) fputs);
  LIBCE("puts", g_puts);
  LIBCE("putchar", +[](int c) { return fputc(c, host_std(1)); });
  LIBCE("fputc", (int (*)(int, FILE *)) fputc);
  LIBCE("putc", (int (*)(int, FILE *)) fputc);
  LIBCE("fgetc", (int (*)(FILE *)) fgetc);
  LIBCE("getc", (int (*)(FILE *)) fgetc);
  LIBCE("ungetc", (int (*)(int, FILE *)) ungetc);
  LIBCE("getwc", (wint_t(*)(FILE *)) fgetwc);
  LIBCE("fputwc", (wint_t(*)(wchar_t, FILE *)) fputwc);
  LIBCE("ungetwc", (wint_t(*)(wint_t, FILE *)) ungetwc);
  LIBCE("fseek", g_fseek);
  LIBCE("ftell", g_ftell);
  LIBCE("fseeko", g_fseek);
  LIBCE("ftello", g_ftell);
  LIBCE("rewind", (void (*)(FILE *)) rewind);
  LIBC("feof", (int (*)(FILE *)) feof);
  LIBC("ferror", (int (*)(FILE *)) ferror);
  LIBC("clearerr", (void (*)(FILE *)) clearerr);
  LIBCE("fileno", g_fileno);
  LIBCE("setvbuf", g_setvbuf);
}

// ---- files ----

template <int N>
static void store(uint8_t *g, int off, uint64_t v) { memcpy(g + off, &v, N); }
#define PUT(S, F, V) store<A64_SZ_##S##_##F>(g, A64_OFF_##S##_##F, (uint64_t) (V))

static int stat_out(int r, const struct stat &s, uint8_t *g) {
  if (r) return r;
  memset(g, 0, A64_SIZEOF_STRUCT_STAT);
  PUT(stat, st_dev, s.st_dev);
  PUT(stat, st_ino, s.st_ino);
  PUT(stat, st_mode, s.st_mode);
  PUT(stat, st_nlink, s.st_nlink);
  PUT(stat, st_uid, s.st_uid);
  PUT(stat, st_gid, s.st_gid);
  PUT(stat, st_rdev, s.st_rdev);
  PUT(stat, st_size, s.st_size);
  PUT(stat, st_blksize, s.st_blksize);
  PUT(stat, st_blocks, s.st_blocks);
  auto time = [&](int off, const struct timespec &t) {
    store<8>(g, off, t.tv_sec);
    store<8>(g, off + 8, t.tv_nsec);
  };
  time(A64_OFF_stat_st_atim, s.st_atim);
  time(A64_OFF_stat_st_mtim, s.st_mtim);
  time(A64_OFF_stat_st_ctim, s.st_ctim);
  return 0;
}
static int g_stat(const char *p, uint8_t *g) {
  struct stat s;
  int r = stat(p, &s);
  return stat_out(r, s, g);
}
static int g_lstat(const char *p, uint8_t *g) {
  struct stat s;
  int r = lstat(p, &s);
  return stat_out(r, s, g);
}
static int g_fstat(int fd, uint8_t *g) {
  struct stat s;
  int r = fstat(fd, &s);
  return stat_out(r, s, g);
}
static int g_fstatat(int fd, const char *p, uint8_t *g, int flags) {
  struct stat s;
  int r = fstatat(fd, p, &s, flags);
  return stat_out(r, s, g);
}
static int g_statvfs(const char *p, uint8_t *g) {
  struct statvfs s;
  if (int r = statvfs(p, &s)) return r;
  memset(g, 0, A64_SIZEOF_STRUCT_STATVFS);
  PUT(statvfs, f_bsize, s.f_bsize);
  PUT(statvfs, f_frsize, s.f_frsize);
  PUT(statvfs, f_blocks, s.f_blocks);
  PUT(statvfs, f_bfree, s.f_bfree);
  PUT(statvfs, f_bavail, s.f_bavail);
  PUT(statvfs, f_files, s.f_files);
  PUT(statvfs, f_ffree, s.f_ffree);
  PUT(statvfs, f_favail, s.f_favail);
  PUT(statvfs, f_fsid, s.f_fsid);
  PUT(statvfs, f_flag, s.f_flag);
  PUT(statvfs, f_namemax, s.f_namemax);
  return 0;
}

// Multi-bit flags first: each is taken out of the value once matched.
static const ErrnoPair open_flags[] = {
    {O_SYNC, A64_O_SYNC},           {O_DSYNC, A64_O_DSYNC},       {O_APPEND, A64_O_APPEND},
    {O_CLOEXEC, A64_O_CLOEXEC},     {O_CREAT, A64_O_CREAT},       {O_DIRECTORY, A64_O_DIRECTORY},
    {O_EXCL, A64_O_EXCL},           {O_NOCTTY, A64_O_NOCTTY},     {O_NOFOLLOW, A64_O_NOFOLLOW},
    {O_NONBLOCK, A64_O_NONBLOCK},   {O_TRUNC, A64_O_TRUNC},
};
static int flags_to_host(int g) {
  int h = g & 3;  // O_RDONLY, O_WRONLY, O_RDWR
  for (auto &f : open_flags)
    if ((g & f.guest) == f.guest) h |= f.host, g &= ~f.guest;
  return h;
}
static int flags_to_guest(int h) {
  int g = h & 3;
  for (auto &f : open_flags)
    if (f.host && (h & f.host) == f.host) g |= f.guest, h &= ~f.host;
  return g;
}
static bool too_big(uint64_t n);
#include "shared_files.inc"
static int g_openat(int fd, const char *p, int flags, int mode) {
  int f = flags_to_host(flags);
  return io_opened(openat(fd, p, f, mode), f);
}
static int g_open(const char *p, int flags, int mode) {
  int f = flags_to_host(flags);
  return io_opened(open(p, f, mode), f);
}
static int g_open_2(const char *p, int flags) { return g_open(p, flags, 0); }
static int g_fcntl(int fd, int cmd, uint64_t arg) {
  switch (cmd) {
    case A64_F_DUPFD: return fcntl(fd, F_DUPFD, (int) arg);
    case A64_F_DUPFD_CLOEXEC: return fcntl(fd, F_DUPFD_CLOEXEC, (int) arg);
    case A64_F_GETFD: return fcntl(fd, F_GETFD);
    case A64_F_SETFD: return fcntl(fd, F_SETFD, (int) arg);
    case A64_F_GETFL: {
      int r = fcntl(fd, F_GETFL);
      return r < 0 ? r : flags_to_guest(r);
    }
    case A64_F_SETFL: return fcntl(fd, F_SETFL, flags_to_host((int) arg));
    case A64_F_SETLK:  // locks are between processes, and there is one
    case A64_F_SETLKW: return fcntl(fd, F_GETFD) < 0 ? -1 : 0;
    case A64_F_GETLK: {
      if (fcntl(fd, F_GETFD) < 0) return -1;
      *(int16_t *) (uintptr_t) (arg + A64_OFF_flock_l_type) = A64_F_UNLCK;
      return 0;
    }
    default: return (int) fail(EINVAL);
  }
}
static int g_ioctl(int fd, int req, uint64_t arg) {
  switch (req) {
    case A64_FIONBIO: return ioctl(fd, FIONBIO, (int *) (uintptr_t) arg);
    case A64_FIONREAD: return ioctl(fd, FIONREAD, (int *) (uintptr_t) arg);
    case A64_TIOCGWINSZ: return ioctl(fd, TIOCGWINSZ, (void *) (uintptr_t) arg);
    default: return (int) fail(ENOTTY);
  }
}
static int64_t g_sendfile(int out, int in, int64_t *off, uint64_t n) {
  char buf[16384];
  uint64_t done = 0;
  while (done < n) {
    size_t want = std::min<uint64_t>(sizeof(buf), n - done);
    ssize_t r = off ? io_pread(in, buf, want, *off) : io_read(in, buf, want);
    if (r < 0) return done ? (int64_t) done : -1;
    if (r == 0) break;
    for (ssize_t w = 0; w < r;) {
      ssize_t k = io_write(out, buf + w, r - w);
      if (k < 0) return done + w ? (int64_t) (done + w) : -1;
      w += k;
    }
    if (off) *off += r;
    done += r;
  }
  return (int64_t) done;
}

static const ErrnoPair sysconfs[] = {
    {_SC_ARG_MAX, A64__SC_ARG_MAX},
    {_SC_CHILD_MAX, A64__SC_CHILD_MAX},
    {_SC_CLK_TCK, A64__SC_CLK_TCK},
    {_SC_LINE_MAX, A64__SC_LINE_MAX},
    {_SC_NGROUPS_MAX, A64__SC_NGROUPS_MAX},
    {_SC_OPEN_MAX, A64__SC_OPEN_MAX},
    {_SC_IOV_MAX, A64__SC_IOV_MAX},
    {_SC_PAGESIZE, A64__SC_PAGESIZE},
    {_SC_PAGESIZE, A64__SC_PAGE_SIZE},
    {_SC_GETGR_R_SIZE_MAX, A64__SC_GETGR_R_SIZE_MAX},
    {_SC_GETPW_R_SIZE_MAX, A64__SC_GETPW_R_SIZE_MAX},
    {_SC_THREAD_STACK_MIN, A64__SC_THREAD_STACK_MIN},
    {_SC_NPROCESSORS_CONF, A64__SC_NPROCESSORS_CONF},
    {_SC_NPROCESSORS_ONLN, A64__SC_NPROCESSORS_ONLN},
    {_SC_PHYS_PAGES, A64__SC_PHYS_PAGES},
    {_SC_AVPHYS_PAGES, A64__SC_AVPHYS_PAGES},
    {_SC_HOST_NAME_MAX, A64__SC_HOST_NAME_MAX},
    {_SC_SYMLOOP_MAX, A64__SC_SYMLOOP_MAX},
};
static int64_t g_sysconf(int name) {
  for (auto &p : sysconfs)
    if (p.guest == name) return sysconf(p.host);
  return fail(EINVAL);
}
static int64_t g_pathconf(const char *path, int name) {
  static const ErrnoPair names[] = {
      {_PC_FILESIZEBITS, A64__PC_FILESIZEBITS}, {_PC_LINK_MAX, A64__PC_LINK_MAX}, {_PC_MAX_CANON, A64__PC_MAX_CANON},
      {_PC_MAX_INPUT, A64__PC_MAX_INPUT},       {_PC_NAME_MAX, A64__PC_NAME_MAX}, {_PC_PATH_MAX, A64__PC_PATH_MAX},
      {_PC_PIPE_BUF, A64__PC_PIPE_BUF},
  };
  for (auto &p : names)
    if (p.guest == name) return pathconf(path, p.host);
  return fail(EINVAL);
}

static void init_files() {
  LIBCE("stat", g_stat);
  LIBCE("lstat", g_lstat);
  LIBCE("fstat", FD1(&g_fstat));
  LIBCE("fstatat", g_fstatat);
  LIBCE("stat64", g_stat);
  LIBCE("lstat64", g_lstat);
  LIBCE("fstat64", FD1(&g_fstat));
  LIBCE("statvfs", g_statvfs);
  LIBCE("open", g_open);
  LIBCE("open64", g_open);
  LIBCE("__open_2", g_open_2);
  LIBCE("openat", g_openat);
  LIBCE("fcntl", FD1(&g_fcntl));
  LIBCE("ioctl", FD1(&g_ioctl));
  LIBCE("sendfile", +[](Fd out, Fd in, int64_t *off, uint64_t n) { return g_sendfile(out, in, off, n); });
  LIBCE("sysconf", g_sysconf);
  LIBCE("pathconf", g_pathconf);
  LIBCE("close", g_close);
  LIBCE("read", FD1(&io_read));
  LIBCE("write", FD1(&io_write));
  LIBCE("pread", FD1(&io_pread));
  LIBCE("pwrite", FD1(&io_pwrite));
  LIBCE("pread64", FD1(&io_pread));
  LIBCE("pwrite64", FD1(&io_pwrite));
  LIBCE("lseek", FD1((off_t(*)(int, off_t, int)) lseek));
  LIBCE("lseek64", FD1((off_t(*)(int, off_t, int)) lseek));
  LIBCE("ftruncate", FD1(&io_ftruncate));
  LIBCE("truncate", +[](const char *p, off_t n) { return shared_truncated_at(p, truncate(p, n)); });
  LIBCE("fsync", FD1((int (*)(int)) fsync));
  LIBCE("dup", FD1((int (*)(int)) dup));
  LIBCE("isatty", FD1((int (*)(int)) isatty));
  LIBCE("access", (int (*)(const char *, int)) access);
  LIBCE("unlink", (int (*)(const char *)) unlink);
  LIBCE("unlinkat", (int (*)(int, const char *, int)) unlinkat);
  LIBCE("remove", (int (*)(const char *)) remove);
  LIBCE("rename", (int (*)(const char *, const char *)) rename);
  LIBCE("link", (int (*)(const char *, const char *)) link);
  LIBCE("symlink", (int (*)(const char *, const char *)) symlink);
  LIBCE("readlink", (ssize_t(*)(const char *, char *, size_t)) readlink);
  LIBCE("realpath", (char *(*) (const char *, char *) ) realpath);
  LIBCE("mkdir", (int (*)(const char *, mode_t)) mkdir);
  LIBCE("rmdir", (int (*)(const char *)) rmdir);
  LIBCE("chdir", (int (*)(const char *)) chdir);
  LIBCE("getcwd", (char *(*) (char *, size_t)) getcwd);
  LIBCE("chmod", (int (*)(const char *, mode_t)) chmod);
  LIBCE("fchmod", (int (*)(int, mode_t)) fchmod);
  LIBCE("fchmodat", (int (*)(int, const char *, mode_t, int)) fchmodat);
  LIBCE("utimensat", (int (*)(int, const char *, const struct timespec *, int)) utimensat);
  LIBCE("opendir", (DIR * (*) (const char *) ) opendir);
  LIBCE("fdopendir", (DIR * (*) (int) ) fdopendir);
  LIBCE("readdir", (struct dirent * (*) (DIR *) ) readdir);
  LIBCE("closedir", (int (*)(DIR *)) closedir);
}

// ---- time ----

// The guest's timespec and timeval have an 8-byte second field at the same offset: a 4-byte host one is
// read correctly in place; results are written out in full.
static int g_clock_gettime(int clock, int64_t *out) {
  struct timespec t;
  int r = clock_gettime((clockid_t) clock, &t);
  if (!r) out[0] = t.tv_sec, out[1] = t.tv_nsec;
  return r;
}
static int g_gettimeofday(int64_t *out, void *) {
  struct timeval t;
  int r = gettimeofday(&t, nullptr);
  if (!r && out) out[0] = t.tv_sec, out[1] = t.tv_usec;
  return r;
}
static int g_nanosleep(const struct timespec *t, int64_t *rem) {
  struct timespec left = {};
  int r = nanosleep(t, &left);
  if (r && rem) rem[0] = left.tv_sec, rem[1] = left.tv_nsec;
  return r;
}
static struct tm tm_in(const uint8_t *g) {
  struct tm t = {};
  memcpy(&t, g, offsetof(struct tm, tm_isdst) + 4);  // nine ints, the same on both sides
  int64_t off;
  uint64_t zone;
  memcpy(&off, g + A64_OFF_tm_tm_gmtoff, 8);
  memcpy(&zone, g + A64_OFF_tm_tm_zone, 8);
  t.tm_gmtoff = (long) off;
  t.tm_zone = (const char *) (uintptr_t) zone;
  return t;
}
static uint8_t *tm_out(const struct tm *t, uint8_t *g) {
  if (!t) return nullptr;
  memset(g, 0, A64_SIZEOF_STRUCT_TM);
  memcpy(g, t, offsetof(struct tm, tm_isdst) + 4);
  PUT(tm, tm_gmtoff, (int64_t) t->tm_gmtoff);
  PUT(tm, tm_zone, guest(t->tm_zone));
  return g;
}
static uint8_t *g_gmtime_r(const time_t *t, uint8_t *g) {
  struct tm h;
  return tm_out(gmtime_r(t, &h), g);
}
// Emscripten's local time is the page's, whatever TZ says: a library that asks for UTC gets it here.
static bool tz_utc() {
#ifdef __EMSCRIPTEN__
  const char *z = getenv("TZ");
  for (const char *u : {"", "UTC", "UTC0", "GMT", "GMT0", "Etc/UTC"})
    if (z && !strcmp(z, u)) return true;
#endif
  return false;
}
static struct tm *host_localtime(const time_t *t, struct tm *out) { return tz_utc() ? gmtime_r(t, out) : localtime_r(t, out); }
static time_t host_mktime(struct tm *t) { return tz_utc() ? timegm(t) : mktime(t); }
static uint8_t *g_localtime_r(const time_t *t, uint8_t *g) {
  struct tm h;
  return tm_out(host_localtime(t, &h), g);
}
static uint8_t guest_tm[A64_SIZEOF_STRUCT_TM];  // gmtime and localtime return static storage
static int64_t g_mktime(uint8_t *g) {
  struct tm t = tm_in(g);
  int64_t r = host_mktime(&t);
  tm_out(&t, g);
  return r;
}
static size_t g_strftime(char *d, size_t n, const char *f, const uint8_t *g) {
  struct tm t = tm_in(g);
  return strftime(d, n, f, &t);
}
static size_t g_strftime_l(char *d, size_t n, const char *f, const uint8_t *g, locale_t l) {
  struct tm t = tm_in(g);
  return strftime_l(d, n, f, &t, l);
}

static void init_time() {
  LIBCE("clock_gettime", g_clock_gettime);
  LIBCE("gettimeofday", g_gettimeofday);
  LIBCE("usleep", +[](uint32_t us) { return usleep(us); });
  LIBC("time", (time_t(*)(time_t *)) time);
  LIBC("clock", +[]() { return (int64_t) clock(); });
  LIBC("difftime", (double (*)(time_t, time_t)) difftime);
  LIBCE("gmtime_r", g_gmtime_r);
  LIBCE("localtime_r", g_localtime_r);
  LIBCE("gmtime", +[](const time_t *t) { return g_gmtime_r(t, guest_tm); });
  LIBCE("localtime", +[](const time_t *t) { return g_localtime_r(t, guest_tm); });
  LIBCE("mktime", g_mktime);
  LIBC("strftime", g_strftime);
  LIBC("strftime_l", g_strftime_l);
}

// ---- threads ----

// bionic's static initialisers for recursive and error-checking mutexes set bits 14-15 of the first word;
// the host's type is elsewhere. Initialise such a mutex on its first use.
static pthread_mutex_t *host_mutex(uint8_t *g) {
  auto *word = (std::atomic<uint32_t> *) g;
  uint32_t w = word->load(std::memory_order_acquire);
  if (__builtin_expect(w == 0x4000 || w == 0x8000, 0)) {
    LASTING static std::mutex lock;
    std::lock_guard<std::mutex> l(lock);
    w = word->load(std::memory_order_acquire);
    if (w == 0x4000 || w == 0x8000) {
      pthread_mutexattr_t a;
      pthread_mutexattr_init(&a);
      pthread_mutexattr_settype(&a, w == 0x4000 ? PTHREAD_MUTEX_RECURSIVE : PTHREAD_MUTEX_ERRORCHECK);
      pthread_mutex_t m;
      pthread_mutex_init(&m, &a);
      // The first word last: another thread sees either the initialiser or a complete mutex.
      memcpy(g + 4, (uint8_t *) &m + 4, sizeof(m) - 4);
      uint32_t first;
      memcpy(&first, &m, 4);
      word->store(first, std::memory_order_release);
    }
  }
  return (pthread_mutex_t *) g;
}
static int g_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a) { return pthread_mutex_init(m, a); }
static int g_mutex_lock(uint8_t *m) { return pthread_mutex_lock(host_mutex(m)); }
static int g_mutex_trylock(uint8_t *m) { return pthread_mutex_trylock(host_mutex(m)); }
static int g_mutex_unlock(uint8_t *m) { return pthread_mutex_unlock(host_mutex(m)); }
static int g_cond_init(pthread_cond_t *c, const uint64_t *attr) {
  // The guest's condattr: the clock, as g_condattr_setclock stores it.
  pthread_condattr_t a;
  pthread_condattr_init(&a);
  if (attr && *attr) pthread_condattr_setclock(&a, (clockid_t) *attr);
  return pthread_cond_init(c, &a);
}
static int g_cond_wait(pthread_cond_t *c, uint8_t *m) { return pthread_cond_wait(c, host_mutex(m)); }
static int g_cond_timedwait(pthread_cond_t *c, uint8_t *m, const struct timespec *t) {
  return pthread_cond_timedwait(c, host_mutex(m), t);
}

// pthread_once and the call that runs guest code: 0 not run, 1 running, 2 done (as in bionic).
static int g_once(std::atomic<int32_t> *o, uint64_t fn) {
  for (;;) {
    int32_t s = o->load(std::memory_order_acquire);
    if (s == 2) return 0;
    if (s == 0 && o->compare_exchange_strong(s, 1)) {
      guest_call(fn);
      o->store(2, std::memory_order_release);
      return 0;
    }
    if (s != 2) usleep(50);
  }
}

// Thread-specific data: the runtime's own keys, so that destructors can be guest code (thread_exit).
LASTING static std::mutex key_lock;
static struct {
  bool used;
  uint64_t dtor;
  uint32_t gen;  // a value set under a deleted key is not seen through a new one
} keys[A64_PTHREAD_KEYS_MAX];
static int g_key_create(uint32_t *k, uint64_t dtor) {
  std::lock_guard<std::mutex> l(key_lock);
  for (uint32_t i = 0; i < A64_PTHREAD_KEYS_MAX; i++) {
    if (keys[i].used) continue;
    keys[i] = {true, dtor, keys[i].gen + 1};
    *k = i | 0x80000000;  // bionic's keys have the top bit set
    return 0;
  }
  return EAGAIN;
}
static int g_key_delete(uint32_t k) {
  std::lock_guard<std::mutex> l(key_lock);
  k &= 0x7fffffff;
  if (k >= A64_PTHREAD_KEYS_MAX || !keys[k].used) return EINVAL;
  keys[k].used = false;
  return 0;
}
static uint64_t g_getspecific(uint32_t k) {
  k &= 0x7fffffff;
  if (k >= A64_PTHREAD_KEYS_MAX) return 0;
  auto &v = thread()->specific[k];
  return v.gen == keys[k].gen ? v.value : 0;
}
static int g_setspecific(uint32_t k, uint64_t value) {
  k &= 0x7fffffff;
  if (k >= A64_PTHREAD_KEYS_MAX || !keys[k].used) return EINVAL;
  thread()->specific[k] = {value, keys[k].gen};
  return 0;
}
static void run_key_destructors(Thread *t) {
  for (int round = 0; round < 4; round++) {
    bool again = false;
    for (uint32_t k = 0; k < A64_PTHREAD_KEYS_MAX; k++) {
      auto &v = t->specific[k];
      if (!v.value || v.gen != keys[k].gen || !keys[k].used) continue;
      uint64_t value = v.value;
      v.value = 0;
      if (keys[k].dtor) guest_call(keys[k].dtor, value), again = true;
    }
    if (!again) return;
  }
}

// The guest's pthread_attr_t (56 bytes): what these functions store in it.
struct GuestAttr {
  uint32_t detached;
  uint64_t stack_size, stack_base;
};
static_assert(sizeof(GuestAttr) <= 56);
struct Start {
  uint64_t fn, arg, stack_size;
};
static void *start_thread(void *p) {
  Start s = *(Start *) p;
  delete (Start *) p;
  new_thread((size_t) std::min<uint64_t>(s.stack_size, 64 << 20));
#ifdef ECV_JVM
  snap_js_ffi_depth++;  // until the thread ends
#endif
  return (void *) (uintptr_t) guest_call(s.fn, s.arg);
}
static int g_create(uint64_t *out, const GuestAttr *attr, uint64_t fn, uint64_t arg) {
  pthread_t t;
  int r = ecv_thread_create(&t, nullptr, start_thread, new Start{fn, arg, attr ? attr->stack_size : 0});
  if (r) return r;
  *out = (uint64_t) (uintptr_t) t;
  if (attr && attr->detached) pthread_detach(t);
  return 0;
}
static int g_join(uint64_t t, uint64_t *ret) {
  void *v = nullptr;
  int r = pthread_join((pthread_t) (uintptr_t) t, &v);
  if (!r && ret) *ret = guest(v);
  return r;
}
static int g_detach(uint64_t t) { return pthread_detach((pthread_t) (uintptr_t) t); }
static uint64_t g_self() { return (uint64_t) (uintptr_t) pthread_self(); }

// The system calls libraries make directly: futexes (std::atomic::wait, static initialisers' guards) and ids.
static int64_t g_syscall(int64_t nr, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
  switch (nr) {
    case 98: {  // futex(addr, op, value, timeout)
      int op = (int) b & 127;
      auto *addr = (uint32_t *) (uintptr_t) a;
      auto *to = (const struct timespec *) (uintptr_t) d;
      if (op != 0 && op != 1) die("guest futex operation %d", op);
#ifdef __EMSCRIPTEN__
      if (op == 1) return emscripten_futex_wake(addr, (int) std::min<uint64_t>(c, INT32_MAX));
      double ms = to ? to->tv_sec * 1e3 + to->tv_nsec / 1e6 : INFINITY;
      int r = emscripten_futex_wait(addr, (uint32_t) c, ms);
      return r < 0 ? fail(-r) : r;
#else
      return syscall(SYS_futex, addr, (int) b, (uint32_t) c, op ? nullptr : to, nullptr, 0);
#endif
    }
    case 178: return (int64_t) (g_self() & 0x7fffffff);  // gettid
    case 172: return getpid();
    case 278: return getentropy((void *) (uintptr_t) a, std::min<uint64_t>(b, 256)) ? -1 : (int64_t) std::min<uint64_t>(b, 256);
    default:
      say("guest syscall(%lld) is not provided", (long long) nr);
      return fail(ENOSYS);
  }
}

static void init_threads() {
  LIBCP("pthread_mutex_init", g_mutex_init);
  LIBCP("pthread_mutex_lock", g_mutex_lock);
  LIBCP("pthread_mutex_trylock", g_mutex_trylock);
  LIBCP("pthread_mutex_unlock", g_mutex_unlock);
  LIBCP("pthread_mutex_destroy", (int (*)(pthread_mutex_t *)) pthread_mutex_destroy);
  LIBCP("pthread_mutexattr_init", (int (*)(pthread_mutexattr_t *)) pthread_mutexattr_init);
  // 0 normal, 1 recursive, 2 errorcheck in bionic and in Linux hosts' libcs.
  LIBCP("pthread_mutexattr_settype", (int (*)(pthread_mutexattr_t *, int)) pthread_mutexattr_settype);
  LIBCP("pthread_mutexattr_destroy", (int (*)(pthread_mutexattr_t *)) pthread_mutexattr_destroy);
  LIBCP("pthread_cond_init", g_cond_init);
  LIBCP("pthread_cond_wait", g_cond_wait);
  LIBCP("pthread_cond_timedwait", g_cond_timedwait);
  LIBCP("pthread_cond_signal", (int (*)(pthread_cond_t *)) pthread_cond_signal);
  LIBCP("pthread_cond_broadcast", (int (*)(pthread_cond_t *)) pthread_cond_broadcast);
  LIBCP("pthread_cond_destroy", (int (*)(pthread_cond_t *)) pthread_cond_destroy);
  LIBCP("pthread_condattr_init", +[](uint64_t *a) { return (int) (*a = 0); });
  LIBCP("pthread_condattr_setclock", +[](uint64_t *a, int c) { return (int) (*a = c, 0); });
  LIBCP("pthread_condattr_destroy", +[](uint64_t *) { return 0; });
  LIBCP("pthread_rwlock_init", +[](pthread_rwlock_t *l, void *) { return pthread_rwlock_init(l, nullptr); });
  LIBCP("pthread_rwlock_rdlock", (int (*)(pthread_rwlock_t *)) pthread_rwlock_rdlock);
  LIBCP("pthread_rwlock_wrlock", (int (*)(pthread_rwlock_t *)) pthread_rwlock_wrlock);
  LIBCP("pthread_rwlock_tryrdlock", (int (*)(pthread_rwlock_t *)) pthread_rwlock_tryrdlock);
  LIBCP("pthread_rwlock_trywrlock", (int (*)(pthread_rwlock_t *)) pthread_rwlock_trywrlock);
  LIBCP("pthread_rwlock_unlock", (int (*)(pthread_rwlock_t *)) pthread_rwlock_unlock);
  LIBCP("pthread_rwlock_destroy", (int (*)(pthread_rwlock_t *)) pthread_rwlock_destroy);
  LIBCP("pthread_once", g_once);
  LIBCP("pthread_key_create", g_key_create);
  LIBCP("pthread_key_delete", g_key_delete);
  LIBC("pthread_getspecific", g_getspecific);
  LIBCP("pthread_setspecific", g_setspecific);
  LIBCP("pthread_create", g_create);
  LIBCP("pthread_join", g_join);
  LIBCP("pthread_detach", g_detach);
  LIBC("pthread_self", g_self);
  LIBC("pthread_equal", +[](uint64_t a, uint64_t b) { return (int) (a == b); });
  LIBCP("pthread_attr_init", +[](GuestAttr *a) { return memset(a, 0, sizeof(*a)), 0; });
  LIBCP("pthread_attr_destroy", +[](GuestAttr *) { return 0; });
  LIBCP("pthread_attr_setdetachstate", +[](GuestAttr *a, int d) { return (int) (a->detached = d, 0); });
  LIBCP("pthread_attr_setstacksize", +[](GuestAttr *a, uint64_t n) { return (int) (a->stack_size = n, 0); });
  LIBCP("pthread_setname_np", +[](uint64_t, const char *) { return 0; });
  LIBC("sched_yield", (int (*)()) sched_yield);
  LIBCE("syscall", g_syscall);
  LIBC("gettid", +[]() { return (int) (g_self() & 0x7fffffff); });
  LIBC("getpid", (pid_t(*)()) getpid);
}

// ---- locales, wide and multibyte characters ----

static char *g_setlocale(int category, const char *name) { return setlocale(category, name); }
static locale_t g_newlocale(int mask, const char *name, locale_t base) {
  static const ErrnoPair masks[] = {
      {LC_CTYPE_MASK, A64_LC_CTYPE_MASK},       {LC_NUMERIC_MASK, A64_LC_NUMERIC_MASK},
      {LC_TIME_MASK, A64_LC_TIME_MASK},         {LC_COLLATE_MASK, A64_LC_COLLATE_MASK},
      {LC_MONETARY_MASK, A64_LC_MONETARY_MASK}, {LC_MESSAGES_MASK, A64_LC_MESSAGES_MASK},
  };
  int h = 0;
  for (auto &m : masks)
    if (mask & m.guest) h |= m.host;
  if ((mask & A64_LC_ALL_MASK) == A64_LC_ALL_MASK) h = LC_ALL_MASK;
  return newlocale(h, name, base);
}
static uint64_t g_uselocale(uint64_t l) {
  locale_t old = uselocale(l == ~0ULL ? LC_GLOBAL_LOCALE : (locale_t) (uintptr_t) l);
  return old == LC_GLOBAL_LOCALE ? ~0ULL : guest(old);
}
static uint8_t *g_localeconv() {
  static thread_local uint8_t g[A64_SIZEOF_STRUCT_LCONV];
  const struct lconv *l = localeconv();
#define P(F) PUT(lconv, F, guest(l->F))
#define C(F) PUT(lconv, F, (uint8_t) l->F)
  P(decimal_point); P(thousands_sep); P(grouping); P(int_curr_symbol); P(currency_symbol); P(mon_decimal_point);
  P(mon_thousands_sep); P(mon_grouping); P(positive_sign); P(negative_sign);
  C(int_frac_digits); C(frac_digits); C(p_cs_precedes); C(p_sep_by_space); C(n_cs_precedes); C(n_sep_by_space);
  C(p_sign_posn); C(n_sign_posn); C(int_p_cs_precedes); C(int_p_sep_by_space); C(int_n_cs_precedes);
  C(int_n_sep_by_space); C(int_p_sign_posn); C(int_n_sign_posn);
#undef P
#undef C
  return g;
}

// bionic's multibyte encoding is UTF-8 in every locale (the hosts' "C" locales are bytes): done here.
// The guest's mbstate_t (8 bytes) holds the bytes of an incomplete character and their count.
struct MbState {
  uint8_t bytes[4];
  uint32_t n;
};
static int64_t g_mbrtowc(uint32_t *out, const char *s, uint64_t n, MbState *st) {
  static thread_local MbState own;
  if (!st) st = &own;
  if (!s) s = "", n = 1, out = nullptr;
  for (uint64_t i = 0; i < n; i++) {
    st->bytes[st->n++] = (uint8_t) s[i];
    uint8_t b = st->bytes[0];
    uint32_t need = b < 0x80 ? 1 : b >= 0xc2 && b < 0xe0 ? 2 : (b & 0xf0) == 0xe0 ? 3 : b >= 0xf0 && b < 0xf5 ? 4 : 0;
    bool ok = need && (st->n == 1 || (st->bytes[st->n - 1] & 0xc0) == 0x80);
    if (ok && st->n < need) continue;
    uint32_t c = b;
    if (ok && need > 1) {
      c = b & (0x7f >> need);
      for (uint32_t k = 1; k < need; k++) c = c << 6 | (st->bytes[k] & 63);
      ok = c >= (need == 2 ? 0x80u : need == 3 ? 0x800u : 0x10000u) && c < 0x110000 && (c < 0xd800 || c >= 0xe000);
    }
    st->n = 0;
    if (!ok) {
      errno = EILSEQ;
      return -1;
    }
    if (out) *out = c;
    return c ? (int64_t) i + 1 : 0;
  }
  return -2;
}
static int64_t g_wcrtomb(char *d, uint32_t c, MbState *st) {
  if (st) st->n = 0;
  if (!d) return 1;
  if (c >= 0x110000 || (c >= 0xd800 && c < 0xe000)) {
    errno = EILSEQ;
    return -1;
  }
  std::string u;
  utf8_put(u, c);
  if (!c) u.assign(1, '\0');
  memcpy(d, u.data(), u.size());
  return (int64_t) u.size();
}
// const char **src: an 8-byte guest pointer, advanced (or cleared at the end of the string).
static int64_t g_mbsnrtowcs(uint32_t *d, uint64_t *src, uint64_t nms, uint64_t len, MbState *st) {
  static thread_local MbState own;
  if (!st) st = &own;
  auto *s = (const char *) (uintptr_t) *src;
  uint64_t k = 0;
  for (; !d || k < len; k++) {
    uint32_t c;
    int64_t r = nms ? g_mbrtowc(&c, s, nms, st) : -2;
    if (r == -1) {
      if (d) *src = guest(s);
      return -1;
    }
    if (r == -2) {
      s += nms;
      break;
    }
    if (d) d[k] = c;
    if (r == 0) {
      if (d) *src = 0;
      return (int64_t) k;
    }
    s += r;
    nms -= (uint64_t) r;
  }
  if (d) *src = guest(s);
  return (int64_t) k;
}
static int64_t g_wcsnrtombs(char *d, uint64_t *src, uint64_t nwc, uint64_t len, MbState *st) {
  auto *s = (const uint32_t *) (uintptr_t) *src;
  uint64_t k = 0;
  for (; nwc; nwc--, s++) {
    char b[4];
    int64_t r = g_wcrtomb(b, *s, st);
    if (r < 0) {
      if (d) *src = guest(s);
      return -1;
    }
    if (d && k + (uint64_t) r > len) break;
    if (d) memcpy(d + k, b, (size_t) r);
    if (!*s) {
      if (d) *src = 0;
      return (int64_t) k;
    }
    k += (uint64_t) r;
  }
  if (d) *src = guest(s);
  return (int64_t) k;
}
static int g_mbtowc(uint32_t *out, const char *s, uint64_t n) {
  MbState st = {};
  if (!s) return 0;
  int64_t r = g_mbrtowc(out, s, n, &st);
  return r < 0 ? -1 : (int) r;
}

static void init_locale() {
  LIBCE("setlocale", g_setlocale);
  LIBCE("newlocale", g_newlocale);
  LIBC("uselocale", g_uselocale);
  LIBC("freelocale", (void (*)(locale_t)) freelocale);
  LIBC("localeconv", g_localeconv);
  LIBC("__ctype_get_mb_cur_max", +[]() { return (uint64_t) 4; });
  LIBCE("mbrtowc", g_mbrtowc);
  LIBCE("mbrlen", +[](const char *s, uint64_t n, MbState *st) { return g_mbrtowc(nullptr, s, n, st); });
  LIBCE("mbtowc", g_mbtowc);
  LIBC("mbsinit", +[](const MbState *st) { return (int) (!st || !st->n); });
  LIBCE("wcrtomb", g_wcrtomb);
  LIBCE("mbsnrtowcs", g_mbsnrtowcs);
  LIBCE("mbsrtowcs", +[](uint32_t *d, uint64_t *s, uint64_t n, MbState *st) {
    return g_mbsnrtowcs(d, s, UINT64_MAX, n, st);
  });
  LIBCE("wcsnrtombs", g_wcsnrtombs);
  LIBCE("wcsrtombs", +[](char *d, uint64_t *s, uint64_t n, MbState *st) {
    return g_wcsnrtombs(d, s, UINT64_MAX, n, st);
  });
  LIBC("btowc", +[](int c) { return c >= 0 && c < 0x80 ? c : -1; });
  LIBC("wctob", +[](uint32_t c) { return c < 0x80 ? (int) c : -1; });

  LIBC("strcoll_l", (int (*)(const char *, const char *, locale_t)) strcoll_l);
  LIBC("strxfrm_l", (size_t(*)(char *, const char *, size_t, locale_t)) strxfrm_l);
  LIBC("wcscoll_l", (int (*)(const wchar_t *, const wchar_t *, locale_t)) wcscoll_l);
  LIBC("wcsxfrm_l", (size_t(*)(wchar_t *, const wchar_t *, size_t, locale_t)) wcsxfrm_l);
  LIBC("strcoll", (int (*)(const char *, const char *)) strcoll);
#define CT(f) LIBC(#f, (int (*)(int)) f)
  CT(isalnum); CT(isalpha); CT(isblank); CT(iscntrl); CT(isdigit); CT(isgraph); CT(islower); CT(isprint);
  CT(ispunct); CT(isspace); CT(isupper); CT(isxdigit); CT(tolower); CT(toupper);
#undef CT
#define WT(f) \
  LIBC(#f, +[](wint_t c) { return (int) !!f(c); }); /* bionic: 0 or 1 */ \
  LIBC(#f "_l", +[](wint_t c, locale_t l) { return (int) !!f##_l(c, l); })
  WT(iswalnum); WT(iswalpha); WT(iswblank); WT(iswcntrl); WT(iswdigit); WT(iswgraph); WT(iswlower); WT(iswprint);
  WT(iswpunct); WT(iswspace); WT(iswupper); WT(iswxdigit);
#undef WT
  LIBC("towlower", (wint_t(*)(wint_t)) towlower);
  LIBC("towupper", (wint_t(*)(wint_t)) towupper);
  LIBC("towlower_l", (wint_t(*)(wint_t, locale_t)) towlower_l);
  LIBC("towupper_l", (wint_t(*)(wint_t, locale_t)) towupper_l);
  LIBC("wcslen", (size_t(*)(const wchar_t *)) wcslen);
  LIBC("wcscmp", (int (*)(const wchar_t *, const wchar_t *)) wcscmp);
  LIBC("wmemchr", (wchar_t * (*) (const wchar_t *, wchar_t, size_t)) wmemchr);
  LIBC("wmemcmp", (int (*)(const wchar_t *, const wchar_t *, size_t)) wmemcmp);
  LIBC("wmemcpy", (wchar_t * (*) (wchar_t *, const wchar_t *, size_t)) wmemcpy);
  LIBC("wmemmove", (wchar_t * (*) (wchar_t *, const wchar_t *, size_t)) wmemmove);
  LIBC("wmemset", (wchar_t * (*) (wchar_t *, wchar_t, size_t)) wmemset);
}

// ---- memory and strings ----

static void *g_memset_chk(void *d, int c, uint64_t n, uint64_t dn) {
  if (n > dn) die("guest __memset_chk overflow");
  return memset(d, c, n);
}
static void *g_memcpy_chk(void *d, const void *s, uint64_t n, uint64_t dn) {
  if (n > dn) die("guest __memcpy_chk overflow");
  return memcpy(d, s, n);
}
static void *g_memmove_chk(void *d, const void *s, uint64_t n, uint64_t dn) {
  if (n > dn) die("guest __memmove_chk overflow");
  return memmove(d, s, n);
}
static uint64_t g_strlen_chk(const char *s, uint64_t n) {
  uint64_t r = strlen(s);
  if (r >= n) die("guest __strlen_chk overflow");
  return r;
}
static char *g_strcpy_chk(char *d, const char *s, uint64_t dn) {
  if (strlen(s) >= dn) die("guest __strcpy_chk overflow");
  return strcpy(d, s);
}
static char *g_strcat_chk(char *d, const char *s, uint64_t dn) {
  if (strlen(d) + strlen(s) >= dn) die("guest __strcat_chk overflow");
  return strcat(d, s);
}
static char *g_strncpy_chk(char *d, const char *s, uint64_t n, uint64_t dn) {
  if (n > dn) die("guest __strncpy_chk overflow");
  return strncpy(d, s, n);
}
// Sizes are 64-bit in the guest: one that does not fit the host is out of memory, not a small block.
static bool too_big(uint64_t n) {
  if (n <= SIZE_MAX / 2) return false;
  errno = ENOMEM;
  return true;
}
static void *g_malloc(uint64_t n) { return too_big(n) ? nullptr : malloc(n); }
static void *g_calloc(uint64_t n, uint64_t m) {
  uint64_t t;
  if (__builtin_mul_overflow(n, m, &t)) t = UINT64_MAX;
  return too_big(t) ? nullptr : calloc(1, t);
}
static void *g_realloc(void *p, uint64_t n) { return too_big(n) ? nullptr : realloc(p, n); }
static int g_posix_memalign(uint64_t *out, uint64_t align, uint64_t n) {
  void *p = nullptr;
  if (too_big(n)) return ENOMEM;
  int r = posix_memalign(&p, std::max<size_t>(align, sizeof(void *)), n);
  if (!r) *out = guest(p);
  return r;
}
static void *g_memalign(uint64_t align, uint64_t n) {
  uint64_t p = 0;
  return g_posix_memalign(&p, align, n) ? nullptr : (void *) (uintptr_t) p;
}
static char *g_strtok_r(char *s, const char *sep, uint64_t *save) {
  char *h = (char *) (uintptr_t) *save;
  char *r = strtok_r(s, sep, &h);
  *save = guest(h);
  return r;
}
static int g_strerror_r(int e, char *d, uint64_t n) {
  const char *m = strerror(errno_to_host(e));
  if (n) snprintf(d, n, "%s", m);
  return strlen(m) < n ? 0 : A64_ERANGE;
}
static const char *g_strerror(int e) { return strerror(errno_to_host(e)); }

// qsort and bsearch call the guest's comparison. A merge sort: any answer it gives is safe.
static int guest_compare(uint64_t cmp, const void *a, const void *b) { return (int) guest_call(cmp, guest(a), guest(b)); }
static void g_qsort(uint8_t *base, uint64_t n, uint64_t size, uint64_t cmp) {
  std::vector<uint8_t> tmp(n * size);
  for (uint64_t w = 1; w < n; w *= 2) {
    for (uint64_t lo = 0; lo < n; lo += 2 * w) {
      uint64_t mid = std::min(lo + w, n), hi = std::min(lo + 2 * w, n), i = lo, j = mid;
      for (uint64_t k = lo; k < hi; k++) {
        bool left = i < mid && (j >= hi || guest_compare(cmp, base + i * size, base + j * size) <= 0);
        memcpy(tmp.data() + k * size, base + (left ? i++ : j++) * size, size);
      }
    }
    memcpy(base, tmp.data(), n * size);
  }
}
static const void *g_bsearch(const void *key, const uint8_t *base, uint64_t n, uint64_t size, uint64_t cmp) {
  while (n) {
    const uint8_t *mid = base + n / 2 * size;
    int c = guest_compare(cmp, key, mid);
    if (!c) return mid;
    if (c > 0) base = mid + size, n -= n / 2 + 1;
    else n /= 2;
  }
  return nullptr;
}

static void init_memory() {
  LIBC("__memset_chk", g_memset_chk);
  LIBC("__memcpy_chk", g_memcpy_chk);
  LIBC("__memmove_chk", g_memmove_chk);
  LIBC("__strlen_chk", g_strlen_chk);
  LIBC("__strcpy_chk", g_strcpy_chk);
  LIBC("__strcat_chk", g_strcat_chk);
  LIBC("__strncpy_chk", g_strncpy_chk);
  LIBCE("malloc", g_malloc);
  LIBCE("calloc", g_calloc);
  LIBCE("realloc", g_realloc);
  LIBC("free", (void (*)(void *)) free);
  LIBCP("posix_memalign", g_posix_memalign);
  LIBCE("memalign", g_memalign);
  LIBCE("aligned_alloc", g_memalign);
  LIBC("memcpy", (void *(*) (void *, const void *, size_t)) memcpy);
  LIBC("memmove", (void *(*) (void *, const void *, size_t)) memmove);
  LIBC("memset", (void *(*) (void *, int, size_t)) memset);
  LIBC("memcmp", (int (*)(const void *, const void *, size_t)) memcmp);
  LIBC("memchr", (const void *(*) (const void *, int, size_t)) memchr);
  LIBC("memrchr", (const void *(*) (const void *, int, size_t)) memrchr);
  LIBC("strlen", (size_t(*)(const char *)) strlen);
  LIBC("strnlen", (size_t(*)(const char *, size_t)) strnlen);
  LIBC("strcmp", (int (*)(const char *, const char *)) strcmp);
  LIBC("strncmp", (int (*)(const char *, const char *, size_t)) strncmp);
  LIBC("strcasecmp", (int (*)(const char *, const char *)) strcasecmp);
  LIBC("strncasecmp", (int (*)(const char *, const char *, size_t)) strncasecmp);
  LIBC("strcpy", (char *(*) (char *, const char *) ) strcpy);
  LIBC("stpcpy", (char *(*) (char *, const char *) ) stpcpy);
  LIBC("strncpy", (char *(*) (char *, const char *, size_t)) strncpy);
  LIBC("strcat", (char *(*) (char *, const char *) ) strcat);
  LIBC("strncat", (char *(*) (char *, const char *, size_t)) strncat);
  LIBC("strchr", (const char *(*) (const char *, int) ) strchr);
  LIBC("strrchr", (const char *(*) (const char *, int) ) strrchr);
  LIBC("strstr", (const char *(*) (const char *, const char *) ) strstr);
  LIBC("strpbrk", (const char *(*) (const char *, const char *) ) strpbrk);
  LIBC("strspn", (size_t(*)(const char *, const char *)) strspn);
  LIBC("strcspn", (size_t(*)(const char *, const char *)) strcspn);
  LIBCE("strdup", (char *(*) (const char *) ) strdup);
  LIBCE("strndup", (char *(*) (const char *, size_t)) strndup);
  LIBC("strtok_r", g_strtok_r);
  LIBC("strerror_r", g_strerror_r);
  LIBC("strerror", g_strerror);
  LIBC("qsort", g_qsort);
  LIBC("bsearch", g_bsearch);
}

// ---- math ----

static void init_math() {
#define D1(fn) \
  LIBCE(#fn, (double (*)(double)) ::fn); \
  LIBCE(#fn "f", (float (*)(float)) ::fn##f)
#define D2(fn) \
  LIBCE(#fn, (double (*)(double, double)) ::fn); \
  LIBCE(#fn "f", (float (*)(float, float)) ::fn##f)
  D1(sqrt); D1(cbrt); D1(sin); D1(cos); D1(tan); D1(asin); D1(acos); D1(atan); D1(sinh); D1(cosh); D1(tanh);
  D1(asinh); D1(acosh); D1(atanh); D1(exp); D1(exp2); D1(expm1); D1(log); D1(log2); D1(log10); D1(log1p);
  D1(floor); D1(ceil); D1(round); D1(trunc); D1(rint); D1(nearbyint); D1(fabs); D1(erf); D1(erfc); D1(tgamma);
  D1(lgamma); D1(logb);
  D2(pow); D2(fmod); D2(atan2); D2(hypot); D2(remainder); D2(fmin); D2(fmax); D2(copysign); D2(fdim); D2(nextafter);
#undef D1
#undef D2
  LIBCE("ldexp", (double (*)(double, int)) ldexp);
  LIBCE("ldexpf", (float (*)(float, int)) ldexpf);
  LIBCE("scalbn", (double (*)(double, int)) scalbn);
  LIBCE("scalbnf", (float (*)(float, int)) scalbnf);
  LIBC("frexp", (double (*)(double, int *)) frexp);
  LIBC("frexpf", (float (*)(float, int *)) frexpf);
  LIBC("modf", (double (*)(double, double *)) modf);
  LIBC("modff", (float (*)(float, float *)) modff);
  LIBC("sincos", +[](double x, double *s, double *c) { *s = sin(x), *c = cos(x); });
  LIBC("sincosf", +[](float x, float *s, float *c) { *s = sinf(x), *c = cosf(x); });
  LIBCE("fma", (double (*)(double, double, double)) fma);
  LIBCE("fmaf", (float (*)(float, float, float)) fmaf);
  LIBCE("ilogb", (int (*)(double)) ilogb);
  LIBC("lround", +[](double x) { return (int64_t) llround(x); });
  LIBC("lroundf", +[](float x) { return (int64_t) llroundf(x); });
  LIBC("llround", +[](double x) { return (int64_t) llround(x); });
  LIBC("lrint", +[](double x) { return (int64_t) llrint(x); });
  LIBC("lrintf", +[](float x) { return (int64_t) llrintf(x); });
  LIBC("llrint", +[](double x) { return (int64_t) llrint(x); });
}

// ---- process ----

static int default_property_get(const char *name, char *value) {
  const char *v = strcmp(name, "ro.build.version.sdk") == 0 ? "30" : "";
  strcpy(value, v);
  return (int) strlen(v);
}
int (*ecv_property_get)(const char *name, char *value) = default_property_get;

static int g_property_get(const char *n, char *v) { return ecv_property_get(n, v); }
static void g_stack_chk_fail() { die("guest __stack_chk_fail"); }
static void g_abort() { die("guest abort()"); }

// dl_iterate_phdr over the translated libraries (the guest's unwinder finds its tables with it).
static int g_dl_iterate_phdr(uint64_t cb, uint64_t data) {
  int r = 0;
  for (size_t i = 0; i < libs.size() && !r; i++) {
    alignas(8) uint8_t g[A64_SIZEOF_STRUCT_DL_PHDR_INFO] = {};
    // The base, with headers relative to it: LLVM's unwinder skips a library whose dlpi_addr is above the
    // address it looks for, as the (wrapped) difference with the link address would be.
    PUT(dl_phdr_info, dlpi_addr, libs[i]->base);
    PUT(dl_phdr_info, dlpi_name, guest(libs[i]->d->name));
    PUT(dl_phdr_info, dlpi_phdr, guest(libs[i]->phdrs.data()));
    PUT(dl_phdr_info, dlpi_phnum, (uint16_t) (libs[i]->phdrs.size() / 56));
    PUT(dl_phdr_info, dlpi_adds, libs.size());
    r = (int) guest_call(cb, guest(g), A64_SIZEOF_STRUCT_DL_PHDR_INFO, data);
  }
  return r;
}

// setjmp and longjmp: what AAPCS64 preserves, in the guest's jmp_buf (32 long longs). The signal mask is
// not saved: there are no signals.
extern "C" void ecv_resume(State *st);
static const uint64_t JMP_MAGIC = 0x6a6d705f65637631ULL;
static uint64_t &xreg(State *st, int i) { return ((Reg *) ((uint8_t *) &st->gpr.x0 + 16 * i))->qword; }
static void t_setjmp(State *st) {
  auto *b = (uint64_t *) (uintptr_t) st->gpr.x0.qword;
  b[0] = JMP_MAGIC;
  b[1] = st->gpr.sp.qword;
  for (int i = 19; i <= 30; i++) b[i - 17] = xreg(st, i);
  for (int i = 8; i < 16; i++) memcpy(&b[i + 6], &st->simd.v[i], 8);
  st->gpr.x0.qword = 0;
}
static void t_longjmp(State *st) {
  auto *b = (const uint64_t *) (uintptr_t) st->gpr.x0.qword;
  int v = (int) st->gpr.x1.qword;
  if (b[0] != JMP_MAGIC) die("longjmp: not a jmp_buf that setjmp filled");
  st->gpr.sp.qword = b[1];
  for (int i = 19; i <= 30; i++) xreg(st, i) = b[i - 17];
  for (int i = 8; i < 16; i++) {
    st->simd.v[i] = 0;
    memcpy(&st->simd.v[i], &b[i + 6], 8);
  }
  st->gpr.x0.qword = v ? (uint32_t) v : 1;
  ecv_resume(st);
}

static void init_process() {
  LIBCR("setjmp", t_setjmp);
  LIBCR("_setjmp", t_setjmp);
  LIBCR("sigsetjmp", t_setjmp);
  LIBCR("longjmp", t_longjmp);
  LIBCR("_longjmp", t_longjmp);
  LIBCR("siglongjmp", t_longjmp);
  LIBC("__cxa_atexit", +[](void *, void *, void *) { return 0; });
  LIBC("__cxa_finalize", +[](void *) {});
  LIBC("__register_atfork", +[](void *, void *, void *, void *) { return 0; });
  LIBC("__stack_chk_fail", g_stack_chk_fail);
  LIBC("__system_property_get", g_property_get);
  LIBC("__errno", g_errno);
  LIBC("abort", g_abort);
  LIBC("exit", (void (*)(int)) exit);
  LIBC("_exit", +[](int code) { shared_store_all(), _exit(code); });
  LIBC("getenv", (char *(*) (const char *) ) getenv);
  LIBC("getauxval", +[](uint64_t) { return (uint64_t) 0; });  // AT_HWCAP: a plain armv8.0 CPU
  LIBC("dl_iterate_phdr", g_dl_iterate_phdr);
  LIBC("dlclose", +[](uint64_t) { return 0; });
  LIBC("rand", (int (*)()) rand);
  LIBC("srand", (void (*)(unsigned)) srand);
  LIBC("random", +[]() { return (int64_t) random(); });
  LIBC("arc4random", +[]() {
    uint32_t v = 0;
    if (getentropy(&v, 4)) die("getentropy failed");
    return v;
  });
}

#include "bionic_posix.inc"

static void init_libc() {
  init_process();
  init_memory();
  init_numbers();
  init_stdio();
  init_files();
  init_time();
  init_threads();
  init_locale();
  init_math();
  init_posix();
}
