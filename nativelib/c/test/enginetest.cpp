// A whole real library, translated: PSDK's engine (librgss_runtime.so: OpenSSL 1.1.1, zlib, Ruby 3.0, and more),
// called through what it exports. Every line compares with an answer known from elsewhere (FIPS and RFC test vectors,
// the host's own computation, Ruby's definition). Built and run by engine.sh.
#include <emscripten.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include "ecv.h"

ECV_DESC(cxx);
ECV_DESC(ecv_rgss_runtime);
static ecv_lib *lib;
static int failed;

static uint64_t P(const void *p) { return (uint64_t) (uintptr_t) p; }
static uint64_t call(const char *f, std::initializer_list<uint64_t> a) {
  uint64_t at = ecv_sym(lib, f);
  if (!at) {
    printf("no %s\n", f);
    exit(1);
  }
  return ecv_call(lib, at, a.begin(), (int) a.size(), nullptr, 0, nullptr);
}
static std::string hex(const void *p, size_t n) {
  std::string s;
  char t[3];
  for (size_t i = 0; i < n; i++) snprintf(t, 3, "%02x", ((const uint8_t *) p)[i]), s += t;
  return s;
}
static void check(const char *what, const std::string &got, const std::string &want) {
  bool ok = got == want;
  failed += !ok;
  printf("%s %s: %s\n", ok ? "ok  " : "FAIL", what, got.substr(0, 150).c_str());
  if (!ok) printf("     expected: %s\n", want.c_str());
  fflush(stdout);
}

static void crypto() {
  uint8_t d[64];
  call("SHA256", {P("abc"), 3, P(d)});
  check("SHA-256", hex(d, 32), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  call("SHA512", {P("abc"), 3, P(d)});
  check("SHA-512", hex(d, 64),
        "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
        "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
  call("MD5", {P("abc"), 3, P(d)});
  check("MD5", hex(d, 16), "900150983cd24fb0d6963f7d28e17f72");
  call("EVP_Digest", {P("abc"), 3, P(d), 0, call("EVP_sha3_256", {}), 0});
  check("SHA3-256", hex(d, 32), "3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532");
  call("PKCS5_PBKDF2_HMAC", {P("password"), 8, P("salt"), 4, 4096, call("EVP_sha256", {}), 32, P(d)});
  check("PBKDF2", hex(d, 32), "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");
  // AES-256-GCM, the GCM specification's test case 14
  uint8_t key[32] = {}, iv[12] = {}, in[16] = {}, out[32], tag[16];
  int n = 0;
  uint64_t c = call("EVP_CIPHER_CTX_new", {});
  call("EVP_EncryptInit_ex", {c, call("EVP_aes_256_gcm", {}), 0, P(key), P(iv)});
  call("EVP_EncryptUpdate", {c, P(out), P(&n), P(in), 16});
  call("EVP_EncryptFinal_ex", {c, P(out + 16), P(&n)});
  call("EVP_CIPHER_CTX_ctrl", {c, 0x10, 16, P(tag)});
  check("AES-256-GCM", hex(out, 16) + " " + hex(tag, 16), "cea7403d4d606b6e074ec5d3baf39d18 d0d1c8a799996bf0265b98b5d48ab919");
}

static void zlib() {
  std::vector<uint8_t> in(1 << 20);
  uint32_t r = 1, crc = ~0u;
  for (size_t i = 0; i < in.size(); i++) {
    if (i % 7 == 0) r = r * 1103515245 + 12345;
    in[i] = (uint8_t) (r >> 16 & 15);
    crc ^= in[i];
    for (int j = 0; j < 8; j++) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
  }
  check("crc32", std::to_string((uint32_t) call("crc32", {0, P(in.data()), in.size()})), std::to_string(~crc));
  std::vector<uint8_t> z(in.size() + 10000), back(in.size());
  uint64_t zn = z.size(), bn = back.size();
  uint64_t a = call("compress", {P(z.data()), P(&zn), P(in.data()), in.size()});
  uint64_t b = call("uncompress", {P(back.data()), P(&bn), P(z.data()), zn});
  bool same = (int) a == 0 && (int) b == 0 && bn == in.size() && back == in && zn < in.size();
  check("compress 1 MB and back", same ? "same" : "different", "same");
}

static std::string ruby(const std::string &code) {
  int state = 0;
  std::string c = "begin; (" + code + ").to_s; rescue Exception => e; \"#{e.class}: #{e.message}\"; end";
  uint64_t v = call("rb_eval_string_protect", {P(c.c_str()), P(&state)});
  if (state) {  // an exception the code could not rescue, such as one of the parser
    v = call("rb_inspect", {call("rb_errinfo", {})});
    call("rb_set_errinfo", {8});  // nil
    return "state " + std::to_string(state) + " " + (const char *) (uintptr_t) call("rb_string_value_cstr", {P(&v)});
  }
  return (const char *) (uintptr_t) call("rb_string_value_cstr", {P(&v)});
}
static void ruby_tests(bool fibers) {
  static char a[4][24] = {"ruby", "--disable=gems", "-e", "nil"};
  static uint64_t gargs[] = {P(a[0]), P(a[1]), P(a[2]), P(a[3]), 0};
  static uint64_t argv = P(gargs);
  static int argc = 4;
  call("ruby_sysinit", {P(&argc), P(&argv)});
  uint64_t base = 0;
  call("ruby_init_stack", {P(&base)});
  call("ruby_init", {});
  uint64_t node = call("ruby_options", {(uint64_t) argc, argv});
  int status = 0;
  check("ruby_options", call("ruby_executable_node", {node, P(&status)}) ? "a program" : "none", "a program");
  check("version", ruby("RUBY_VERSION + ' ' + RUBY_PLATFORM"), "3.0.7 aarch64-linux-android-android");
  check("integers", ruby("(1..20).reduce(:*)"), "2432902008176640000");
  check("big numbers", ruby("3**200 % 10**40"), "4574961739092490901302182994384699044001");
  check("floats", ruby("[Math.sqrt(2), 0.1 + 0.2, 1e100.to_s, (2.5).round, Math.atan2(0, -1)].inspect"),
        "[1.4142135623730951, 0.30000000000000004, \"1.0e+100\", 3, 3.141592653589793]");
  check("strings", ruby("'Pokémon'.force_encoding('UTF-8').upcase + ' %05.2f|%-5s|' % [3.14159, 'ab'] + 'héllo'.force_encoding('UTF-8').length.to_s"), "POKÉMON 03.14|ab   |5");
  check("regular expressions", ruby("'2021-12-14'.gsub(/(\\d+)-(\\d+)-(\\d+)/, '\\3/\\2/\\1')"), "14/12/2021");
  check("blocks, hashes, sorting",
        ruby("%w[pear fig apple kiwi].group_by(&:size).sort.map { |k, v| \"#{k}:#{v.sort.join(',')}\" }.join(' ')"), "3:fig 4:kiwi,pear 5:apple");
  check("exceptions (longjmp)", ruby("begin; Integer('x'); rescue ArgumentError => e; e.message; ensure; $z = 1; end"),
        "invalid value for Integer(): \"x\"");
  check("catch/throw", ruby("catch(:d) { 10.times { |i| throw :d, i if i == 7 }; -1 }"), "7");
  check("garbage collection", ruby("a = []; 200_000.times { |i| a << \"s#{i}\"; a.shift if a.size > 1000 }; GC.start; a.last + ' ' + (GC.count > 0).to_s"),
        "s199999 true");
  check("recursion", ruby("f = ->(n) { n < 2 ? n : f.(n - 1) + f.(n - 2) }; f.(22)"), "17711");
  check("stack overflow", ruby("def deep(n) deep(n + 1) end; begin; deep(0); rescue SystemStackError => e; e.class; end"), "SystemStackError");
  check("pack", ruby("[1, 2.5, 'ab'].pack('NEa4').unpack('NEa4').inspect"), "[1, 2.5, \"ab\\x00\\x00\"]");
  check("classes", ruby("class Pt; attr_reader :x; def initialize(x) @x = x end; def <=>(o) x <=> o.x end; include Comparable end; "
                        "[Pt.new(3), Pt.new(9), Pt.new(5)].max.x"), "9");
  check("threads", ruby("q = Queue.new; t = Thread.new { 3.times { |i| q << i * i }; :done }; t.value.to_s + 3.times.map { q.pop }.inspect"), "done[0, 1, 4]");
  if (fibers)  // not supported: the program stops, with a message
    check("fibers", ruby("f = Fiber.new { 3.times { |i| Fiber.yield i }; :end }; 4.times.map { f.resume }.inspect"), "[0, 1, 2, :end]");
  check("ruby_cleanup", std::to_string((int) call("ruby_cleanup", {0})), "0");  // ends its timer thread
}

int main(int argc, char **argv) {
  ecv_load(&cxx_desc);
  lib = ecv_load(&ecv_rgss_runtime_desc);
  printf("loaded, %s\n", (const char *) (uintptr_t) call("OpenSSL_version", {0}));
  fflush(stdout);
  crypto();
  zlib();
  ruby_tests(argc > 1 && !strcmp(argv[1], "fibers"));
  printf("%d failed\n", failed);
  fflush(stdout);
  emscripten_force_exit(failed != 0);  // _Exit from a worker leaves Node running while others live
}
