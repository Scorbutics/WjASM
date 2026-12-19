// Phase 2's test library: what an app's C++ code asks of libc++_shared and, through it, of bionic.
// Built twice from this source: as an arm64 .so against libc++_shared (translated by nativelib/c), and
// statically into an arm64 program run under unkernel (the reference). Both print the same report.
//   cxx_test(out, size): writes the report into out; returns its length.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <iomanip>
#include <iostream>
#include <locale>
#include <map>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <sstream>
#include <string>
#include <thread>
#include <sys/stat.h>
#include <unordered_map>
#include <vector>

static std::string report;

static void line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void line(const char *fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);  // vsnprintf with a va_list the library built
  va_end(ap);
  report += buf;
  report += '\n';
}

void eh_report(void (*line)(const char *fmt, ...));  // ehtest.cpp
void posix_report(void (*line)(const char *fmt, ...));  // posixtest.cpp
void fiber_report(void (*line)(const char *fmt, ...));  // fibertest.cpp

static std::once_flag once;
static int once_count;

extern "C" __attribute__((visibility("default"))) long cxx_test(char *out, long size) {
  report.clear();
  // strings and numbers
  std::string s = "hello";
  s += ", world";
  s.insert(0, "[");
  s.append("]");
  line("string %s %zu %d", s.c_str(), s.size(), (int)s.find("world"));
  line("to_string %s %s %s", std::to_string(123456789012LL).c_str(), std::to_string(-7).c_str(),
       std::to_string(2.5).c_str());
  line("stoi %d stol %ld stoll %lld stoul %lu", std::stoi("-42"), std::stol("1234567890123"),
       std::stoll("-9000000000000"), std::stoul("4000000000"));
  line("stod %.17g stof %.9g stold %.20Lg", std::stod("3.141592653589793"), (double)std::stof("0.1"),
       std::stold("1.000000000000000000001"));
  // printf conversions
  long double ld = 1.0L / 3.0L;
  line("printf [%d] [%5d] [%-5d|] [%05d] [%x] [%X] [%o] [%c] [%%] [%s] [%.3s]", 42, 42, 42, 42, 255, 255, 8, 'Z',
       "str", "truncate");
  line("printf long [%ld] [%lu] [%lld] [%zu] [%zd] [%jd] [%td]", -1234567890123L, 18000000000000000000UL,
       -5LL, (size_t)123456789012ULL, (ssize_t)-3, (intmax_t)77, (ptrdiff_t)-9);
  line("printf float [%f] [%.2f] [%10.3e] [%g] [%G] [%a]", 1.5, 2.345, 12345.678, 0.0001, 1e20, 1.0);
  line("long double [%Lf] [%.25Lg]", ld, ld);  // binary128: an x86_64 host's is narrower
  line("printf special [%f] [%f] [%e] [%+d] [% d] [%#x] [%#o]", INFINITY, -NAN, 0.0, 5, 5, 255, 8);
  // (no %n: bionic aborts on it)
  char small[8];
  int full = snprintf(small, sizeof small, "%s", "0123456789");
  line("snprintf truncates: %s %d", small, full);
  // scanf
  int si = 0;
  long sl = 0;
  double sd = 0;
  char sw[16] = {0};
  unsigned long long su = 0;
  int got = sscanf("17 -9876543210 2.75 word 18446744073709551615", "%d %ld %lf %15s %llu", &si, &sl, &sd, sw, &su);
  line("sscanf %d: %d %ld %g %s %llu", got, si, sl, sd, sw, su);
  // errno
  errno = 0;
  long big = strtol("99999999999999999999", nullptr, 10);
  line("strtol overflow %ld erange %d", big, errno == ERANGE);
  errno = 0;
  char *end = nullptr;
  double d = strtod("12.5xyz", &end);
  line("strtod %g end '%s' errno %d", d, end, errno);
  // streams
  std::ostringstream os;
  os << 42 << ' ' << std::hex << 255 << ' ' << std::dec << std::fixed << std::setprecision(3) << 3.14159 << ' '
     << std::setw(6) << std::setfill('*') << 7;
  line("ostringstream %s", os.str().c_str());
  std::istringstream is("10 20 30.5 text");
  int a = 0, b = 0;
  double c = 0;
  std::string t;
  is >> a >> b >> c >> t;
  line("istringstream %d %d %g %s", a, b, c, t.c_str());
  // containers and algorithms
  std::vector<int> v = {5, 3, 9, 1, 7};
  std::sort(v.begin(), v.end());
  std::map<std::string, int> m = {{"b", 2}, {"a", 1}, {"c", 3}};
  std::unordered_map<int, std::string> um;
  for (int i = 0; i < 100; i++) um[i * 7] = std::to_string(i);
  std::string ms;
  for (auto &kv : m) ms += kv.first + "=" + std::to_string(kv.second) + ";";
  line("containers %d %d %d %d %d | %s | %zu %s", v[0], v[1], v[2], v[3], v[4], ms.c_str(), um.size(), um[693].c_str());
  // locale and ctype
  std::locale loc("C");
  line("ctype %c %c %d %d %d", std::toupper('q', loc), std::tolower('Q', loc), (int)std::isdigit('5', loc),
       (int)iswalpha(L'x'), (int)iswspace(L'\t'));
  // threads' objects (one thread)
  std::mutex mu;
  std::recursive_mutex rm;
  std::condition_variable cv;
  {
    std::lock_guard<std::mutex> g(mu);
    std::lock_guard<std::recursive_mutex> g1(rm);
    std::lock_guard<std::recursive_mutex> g2(rm);
  }
  std::call_once(once, [] { once_count++; });
  std::call_once(once, [] { once_count++; });
  cv.notify_all();
  line("sync once %d try_lock %d", once_count, (int)mu.try_lock());
  mu.unlock();
  // the system
  timespec ts{};
  int cr = clock_gettime(CLOCK_MONOTONIC, &ts);
  line("clock %d %d", cr, ts.tv_nsec >= 0 && ts.tv_nsec < 1000000000);
  struct stat st {};
  int sr = stat("/", &st);
  line("stat / %d dir %d", sr, S_ISDIR(st.st_mode));
  errno = 0;
  int nr = stat("/no/such/path", &st);
  line("stat missing %d enoent %d", nr, errno == ENOENT);
  // four threads: atomics of every width, a mutex, a condition variable, thread-local data
  {
    const int T = 4, N = 20000;
    std::atomic<uint8_t> a8{0};
    std::atomic<uint16_t> a16{0};
    std::atomic<uint32_t> a32{0}, bits{0}, peak{0};
    std::atomic<uint64_t> a64{0};
    uint64_t plain = 0, tls_sum = 0;
    int ready = 0;
    bool go = false;
    std::mutex m;
    std::condition_variable c;
    auto shared = std::make_shared<int>(7);
    static thread_local uint64_t mine;
    std::vector<std::thread> ts;
    for (int t = 0; t < T; t++)
      ts.emplace_back([&, t, shared] {
        {
          std::unique_lock<std::mutex> l(m);
          ready++;
          c.notify_all();
          c.wait(l, [&] { return go; });
        }
        mine = 0;
        for (int i = 0; i < N; i++) {
          a8.fetch_add(1);
          a16.fetch_add(3, std::memory_order_relaxed);
          a32.fetch_add(5, std::memory_order_acq_rel);
          a64.fetch_add(0x100000001ull);
          bits.fetch_xor(1u << (i % 32));
          uint32_t v = t * N + i, p = peak.load();
          while (p < v && !peak.compare_exchange_weak(p, v)) {
          }
          auto copy = shared;  // the reference count
          mine += *copy;
          if (i % 16 == 0) {
            std::lock_guard<std::mutex> l(m);
            plain++;
          }
        }
        std::lock_guard<std::mutex> l(m);
        tls_sum += mine;
      });
    {
      std::unique_lock<std::mutex> l(m);
      c.wait(l, [&] { return ready == T; });
      go = true;
      c.notify_all();
    }
    for (auto &t : ts) t.join();
    ts.clear();
    line("threads %u %u %u %llu bits %x peak %u plain %llu tls %llu refs %ld", a8.load(), a16.load(), a32.load(),
         (unsigned long long)a64.load(), bits.load(), peak.load(), (unsigned long long)plain,
         (unsigned long long)tls_sum, shared.use_count());
  }
  {  // Exclusives by hand: a store after its load, one whose reservation clrex dropped, and one tried again.
    uint64_t word = 5, seen[3];
    uint32_t r[3];
    asm("ldaxr %0, [%6]\n stlxr %w3, %7, [%6]\n"
        "ldaxr %1, [%6]\n clrex\n stlxr %w4, %8, [%6]\n"
        "ldxr %2, [%6]\n stxr %w5, %9, [%6]\n"
        : "=&r"(seen[0]), "=&r"(seen[1]), "=&r"(seen[2]), "=&r"(r[0]), "=&r"(r[1]), "=&r"(r[2])
        : "r"(&word), "r"(6ull), "r"(7ull), "r"(8ull)
        : "memory", "cc");
    line("exclusives %llu %llu %llu stored %u %u %u, now %llu", (unsigned long long) seen[0], (unsigned long long) seen[1],
         (unsigned long long) seen[2], !r[0], !r[1], !r[2], (unsigned long long) word);
  }
  line("math %.17g %.17g %.17g", std::sqrt(2.0), std::fmod(10.5, 3.0), std::ldexp(1.0, -3));
  eh_report(line);
  posix_report(line);
  fiber_report(line);
  std::cout << "cout works " << 123 << std::endl;  // stdout through bionic's __sF
  long n = std::min<long>(size - 1, report.size());
  memcpy(out, report.data(), n);
  out[n] = 0;
  return n;
}

#ifdef REFERENCE  // the reference program: the same code, linked statically, run as real arm64
extern "C" uint64_t co_copied(void);  // fibertest.cpp
int main(int argc, char **) {
  if (argc > 1) return printf("co_copied: %d\n", (int) co_copied()), 0;
  static char out[8192];
  cxx_test(out, sizeof out);
  fputs(out, stdout);
  return 0;
}
#endif
