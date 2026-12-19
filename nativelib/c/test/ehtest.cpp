// Phase 3's test: C++ exceptions and setjmp/longjmp, part of cxxtest's report (cxxtest.cpp).
#include <jni.h>
#include <setjmp.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#define NOINLINE __attribute__((noinline))

static thread_local std::string trail;  // what ran, in order

struct Trace {
  char c;
  explicit Trace(char c) : c(c) { trail += c; }
  ~Trace() { trail += (char)(c - 'a' + 'A'); }
};
struct Base : std::exception {
  int v;
  explicit Base(int v) : v(v) {}
  const char *what() const noexcept override { return "base"; }
};
struct Other {
  virtual ~Other() = default;
  long pad = 5;
};
struct Derived : Other, Base {  // catching Base adjusts the pointer
  explicit Derived(int v) : Base(v) {}
  const char *what() const noexcept override { return "derived"; }
};

// Every frame has a destructor to run and live values in callee-saved registers.
NOINLINE static long deep(int n, long a, double d, std::function<void()> &f) {
  Trace t((char)('a' + n % 26));
  long k = a * 3 + n;
  double e = d * 1.5 + n;
  if (n == 0) f();
  long r = deep(n - 1, k, e, f);
  return r + k + (long)e;
}
// The innermost of several activations of one function must catch.
NOINLINE static int recurse(int n, int catch_at) {
  Trace t((char)('a' + n));
  try {
    if (n == 0) throw n + 100;
    return recurse(n - 1, catch_at) + 1;
  } catch (int &v) {
    if (n < catch_at) throw;
    return v * 1000 + n;
  }
}
NOINLINE static int by_switch(int k) {  // a jump table and landing pads in one function
  Trace t('s');
  try {
    switch (k) {
      case 0: throw 1;
      case 1: throw 2L;
      case 2: throw std::string("three");
      case 3: throw Derived(4);
      case 4: throw "five";
      case 5: return 600;
      case 6: throw std::bad_alloc();
      default: throw 8.5;
    }
  } catch (int v) {
    return 10 + v;
  } catch (long v) {
    return 20 + (int)v;
  } catch (const std::string &s) {
    return 30 + (int)s.size();
  } catch (const Base &b) {
    return 40 + b.v + (strcmp(b.what(), "derived") ? 1000 : 0);
  } catch (const char *s) {
    return 50 + (int)strlen(s);
  } catch (const std::exception &) {
    return 60;
  } catch (...) {
    return 70;
  }
}
struct Member {
  Trace t;
  Member(char c, bool boom) : t(c) {
    if (boom) throw std::runtime_error("constructor");
  }
};
struct Whole {
  Member a, b, c;
  Whole() try : a('x', false), b('y', false), c('z', true) {
  } catch (const std::exception &e) {
    trail += '(';
    trail += e.what();
    trail += ')';
  }
};

static jmp_buf env, outer;
NOINLINE static void jump(int depth, int v) {
  volatile char pad[200];
  pad[depth % 200] = 1;
  if (!depth) longjmp(env, v);
  jump(depth - 1, v);
  pad[0] = 2;
}
NOINLINE static void jump_alloca(int n, int v) {
  char *p = (char *)alloca(n);
  memset(p, v, n);
  jump(p[n / 2] % 4, v);
}

// setjmp: values that live in callee-saved registers across it must survive.
NOINLINE static long jumps(long a, long b, double d) {
  volatile int n = 0;
  long x = a * 7, y = b ^ 0x55;
  double e = d / 3;
  int r = setjmp(env);
  if (r) n = n + r;
  if (n < 10) jump(n, 2);
  if (n < 100) jump_alloca(64 + n, 30);
  return n * 1000000L + x + y + (long)(e * 100);
}
// Interpreters' shape: protected calls nest, an error unwinds to the innermost one that wants it.
static int protect(int level, int target) {
  jmp_buf saved;
  memcpy(&saved, &env, sizeof env);
  int r = _setjmp(env);
  if (!r) {
    if (level) r = protect(level - 1, target);
    else _longjmp(env, target);
  } else if (r > 1) {
    memcpy(&env, &saved, sizeof env);
    if (level < 5) _longjmp(env, r - 1);
  }
  memcpy(&env, &saved, sizeof env);
  return r * 10 + level;
}

static int compare_throws(const void *a, const void *b) {
  int x = *(const int *)a, y = *(const int *)b;
  if (x == 13 || y == 13) throw x + y;
  return x - y;
}

// For the timings (run_cxxtest.cpp bench).
NOINLINE static int leaf(int i) {
  Trace *t = nullptr;
  std::unique_ptr<Trace> p(t);
  if (i < 0) throw i;
  static volatile int sink;
  sink = i;
  return 1;
}
NOINLINE static int down(int n) {
  std::unique_ptr<int> p;                  // a landing pad in every frame,
  __asm__ volatile("" : : "r"(&p) : "memory");  // and a frame for every call: no turning it into a loop
  if (!n) throw 1;
  return down(n - 1) + (p ? 1 : 0);
}
extern "C" __attribute__((visibility("default"))) long eh_spin(long kind, long n) {
  volatile long r = 0;
  for (volatile long i = 0; i < n; i = i + 1) {
    if (kind == 0) r = r + leaf(1);
    else if (kind == 1 || kind == 2) {
      try {
        down(kind == 1 ? 0 : 9);
      } catch (int v) {
        r = r + v;
      }
    } else {
      int v = _setjmp(outer);
      if (kind == 4 && !v) _longjmp(outer, 1);
      r = r + 1;
    }
  }
  return r;
}

// From Java (probes/nativelib/src/nativelib/CxxTest.java).
NOINLINE static int fail_at(int depth) {
  std::vector<int> v(depth + 1);
  if (!depth) return v.at(1);
  return fail_at(depth - 1) + v[0];
}
extern "C" JNIEXPORT void JNICALL Java_nativelib_CxxTest_fail(JNIEnv *env, jclass, jint depth) {
  try {
    fail_at(depth);
  } catch (const std::exception &e) {
    env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), (e.what() + (" " + std::to_string(depth))).c_str());
  }
}
extern "C" long cxx_test(char *out, long size);
extern "C" JNIEXPORT jstring JNICALL Java_nativelib_CxxTest_report(JNIEnv *env, jclass) {
  std::string out(65536, 0);
  cxx_test(out.data(), (long)out.size());
  return env->NewStringUTF(out.c_str());
}

void eh_report(void (*line)(const char *fmt, ...)) {
  // through many frames, with their destructors in order
  for (int n : {0, 3, 12}) {
    trail.clear();
    std::function<void()> f = [] { throw Derived(42); };
    long live = n * 11 + 1;
    double fl = n * 0.5 + 0.25;
    try {
      live += deep(n, 5, 0.5, f);
    } catch (const Base &b) {
      line("throw %d: %s %d trail %s live %ld %.2f", n, b.what(), b.v, trail.c_str(), live, fl);
    }
  }
  trail.clear();
  int a = recurse(6, 0), b = recurse(6, 3), c = recurse(6, 6);
  line("recursion %d %d %d %s", a, b, c, trail.c_str());
  std::string s;
  trail.clear();
  for (int k = 0; k < 8; k++) s += std::to_string(by_switch(k)) + " ";
  line("types %s%s", s.c_str(), trail.c_str());
  // thrown inside libc++_shared, caught here
  s.clear();
  for (int k = 0; k < 6; k++) {
    try {
      std::vector<int> v(3);
      std::string t = "abc";
      if (k == 0) v.at(7) = 1;
      if (k == 1) (void)std::stoi("not a number");
      if (k == 2) (void)std::stoi("99999999999999");
      if (k == 3) (void)t.substr(9);
      if (k == 4) (void)std::map<int, int>{{1, 2}}.at(5);
      if (k == 5) std::function<void()>()();
    } catch (const std::out_of_range &e) {
      s += std::string("[range ") + e.what() + "]";
    } catch (const std::invalid_argument &e) {
      s += std::string("[argument ") + e.what() + "]";
    } catch (const std::exception &e) {
      s += "[other]";
    }
  }
  line("library %s", s.c_str());
  std::istringstream in("12 x");
  in.exceptions(std::ios::failbit);
  int v = 0, w = 0;
  try {
    in >> v >> w;
  } catch (const std::ios_base::failure &) {
    line("stream %d %d fail %d", v, w, in.fail());
  }
  // rethrow, nested, exception_ptr
  trail.clear();
  std::exception_ptr kept;
  try {
    try {
      Trace t('o');
      throw std::runtime_error("inner");
    } catch (...) {
      kept = std::current_exception();
      Trace t('p');
      std::throw_with_nested(std::logic_error("outer"));
    }
  } catch (const std::exception &e) {
    std::string n = "none";
    try {
      std::rethrow_if_nested(e);
    } catch (const std::exception &i) {
      n = i.what();
    }
    line("nested %s / %s %s uncaught %d", e.what(), n.c_str(), trail.c_str(), std::uncaught_exceptions());
  }
  try {
    std::rethrow_exception(kept);
  } catch (const std::runtime_error &e) {
    line("exception_ptr %s", e.what());
  }
  trail.clear();
  try {
    Whole whole;
  } catch (const std::exception &e) {
    line("constructor %s %s", trail.c_str(), e.what());
  }
  // across threads, and through call_once, which must run again
  auto fut = std::async(std::launch::async, []() -> int { throw Derived(9); });
  try {
    fut.get();
  } catch (const Base &e) {
    line("future %s %d", e.what(), e.v);
  }
  std::once_flag flag;
  int tries = 0;
  for (int i = 0; i < 4; i++) {
    try {
      std::call_once(flag, [&] {
        if (++tries < 3) throw tries;
      });
    } catch (int) {
    }
  }
  line("call_once tries %d", tries);
  std::vector<std::thread> ts;
  std::mutex m;
  long sum = 0;
  for (int t = 0; t < 4; t++)
    ts.emplace_back([&, t] {
      long mine = 0;
      for (int i = 0; i < 200; i++) {
        try {
          trail.clear();
          std::function<void()> f = [&] { throw t * 1000 + i; };
          deep(i % 9, i, 1.0, f);
        } catch (int x) {
          mine += x + (long)trail.size();
        }
      }
      std::lock_guard<std::mutex> l(m);
      sum += mine;
    });
  for (auto &t : ts) t.join();
  line("threads %ld", sum);
  // through the host's qsort, called with a comparison that throws
  int arr[] = {5, 3, 13, 1, 9};
  try {
    qsort(arr, 5, sizeof(int), compare_throws);
    line("qsort returned");
  } catch (int) {
    line("qsort threw");
  }
  // setjmp
  long j = jumps(123456, 99, 2.5);
  int p1 = protect(3, 1), p2 = protect(4, 3), p3 = protect(9, 4);
  line("longjmp %ld protect %d %d %d", j, p1, p2, p3);
  int z = setjmp(outer);
  if (!z) longjmp(outer, 0);  // 0 becomes 1
  line("longjmp 0 gives %d", z);
  // both: a longjmp out of a catch block, then another exception
  volatile int stage = 0;
  if (!setjmp(outer)) {
    try {
      throw 1;
    } catch (int) {
      stage = stage + 1;
      longjmp(outer, 1);
    }
  }
  try {
    throw 2;
  } catch (int x) {
    stage = stage + 10 * x;
  }
  line("mixed %d", (int)stage);
}
