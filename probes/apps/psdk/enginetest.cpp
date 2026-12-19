// A whole real library, translated: PSDK's engine (librgss_runtime.so: OpenSSL 1.1.1, zlib, Ruby 3.0, and more),
// called through what it exports. Every line compares with an answer known from elsewhere (FIPS and RFC test vectors,
// the host's own computation, Ruby's definition). Built and run by engine.sh.
#include <emscripten.h>
#include <emscripten/heap.h>

#include <sys/stat.h>
#include <unistd.h>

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
static void ruby_tests() {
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
  // Ruby's own coroutine_transfer, in assembly (rt/fibers.inc).
  check("fibers", ruby("f = Fiber.new { 3.times { |i| Fiber.yield i }; :end }; 4.times.map { f.resume }.inspect"), "[0, 1, 2, :end]");
  check("values both ways", ruby("f = Fiber.new { |x| loop { x = Fiber.yield(x * 2) } }; [f.resume(1), f.resume(5), f.resume(21)].inspect"), "[2, 10, 42]");
  check("Enumerator#next", ruby("e = [3, 1, 2].each; r = []; loop { r << e.next }; r << :stop; r.inspect"), "[3, 1, 2, :stop]");
  check("endless enumerator", ruby("e = Enumerator.new { |y| a, b = 0, 1; loop { y << a; a, b = b, a + b } }; e.next; e.lazy.select(&:even?).first(8).inspect"),
        "[0, 2, 8, 34, 144, 610, 2584, 10946]");
  check("an exception out of a fiber", ruby("require 'fiber'; f = Fiber.new { Fiber.yield 1; raise ArgumentError, 'inside' }; f.resume; begin; f.resume; rescue => e; \"#{e.class} #{e.message} #{f.alive?}\"; end"),
        "ArgumentError inside false");
  check("a dead fiber", ruby("f = Fiber.new {}; f.resume; begin; f.resume; rescue FiberError => e; e.class; end"), "FiberError");
  check("500 fibers at once", ruby("fs = Array.new(500) { |i| Fiber.new { s = 'x' * i; Fiber.yield s.size; GC.start if i == 250; s.size * 2 } }; "
                                   "[fs.sum(&:resume), fs.reverse.sum(&:resume)].inspect"), "[124750, 249500]");
  check("20,000 fibers, half left suspended", ruby("n = 0; 20_000.times { |i| f = Fiber.new { Fiber.yield 1; 2 }; n += f.resume; n += f.resume if i.even?; GC.start if i % 500 == 0 }; n"), "40000");
  printf("     (heap: %u MB)\n", (unsigned) (emscripten_get_heap_size() >> 20));
  // As PSDK's map events do (024 Interpreter_1.rb, create_fiber): an ensure, a nested call that yields, one step a frame.
  check("an event interpreter", ruby("class Ev; attr_reader :log; def initialize; @log = []; @f = Fiber.new { begin; instance_exec { 3.times { |i| @log << i; wait(2) } }; ensure; @f = nil; end }; end; "
                                     "def wait(n) n.times { Fiber.yield(true) } end; def update; @f&.resume; @f ? true : false; end; end; "
                                     "e = Ev.new; t = 0; t += 1 while e.update; [t, e.log].inspect"), "[6, [0, 1, 2]]");
  check("fibers in a thread", ruby("3.times.map { |k| Thread.new { f = Fiber.new { 100.times { |i| Fiber.yield i * k; Thread.pass }; 0 }; 101.times.sum { f.resume } } }.map(&:value).inspect"),
        "[0, 4950, 9900]");
  check("stack overflow in a fiber", ruby("f = Fiber.new { begin; deep(0); rescue SystemStackError => e; e.class; end }; [f.resume, 1 + 1].inspect"), "[SystemStackError, 2]");
  check("deep C calls in a fiber", ruby("f = Fiber.new { a = []; 200.times { a = [a] }; b = a.flatten; s = a.inspect; Fiber.yield s.size; [a].hash == [a].hash }; [f.resume, f.resume].inspect"), "[402, true]");
  check("the thread's own overflow again", ruby("begin; deep(0); rescue SystemStackError => e; e.class; end"), "SystemStackError");
  double t0 = emscripten_get_now();
  check("100,000 resumes", ruby("f = Fiber.new { loop { Fiber.yield 1 } }; n = 0; 100_000.times { n += f.resume }; n"), "100000");
  printf("     (%.1f us each)\n", (emscripten_get_now() - t0) / 100);
  check("ruby_cleanup", std::to_string((int) call("ruby_cleanup", {0})), "0");  // ends its timer thread
}

// The engine's own Ruby, started as an app does (embedded-ruby-vm): its files unpacked, an interpreter created, scripts
// queued. It runs on threads of the engine's, which talk over socket pairs and take over descriptors 1 and 2.
static void vm_tests() {
  int console = dup(1);
  static uint8_t error[8192];
  static const char dir[] = "/tmp/ruby-vm";
  mkdir(dir, 0755);
  double t0 = emscripten_get_now();
  uint64_t layout = call("assets_bootstrap", {P(dir), P(error)});
  if (!layout) {
    dprintf(console, "FAIL assets_bootstrap\n");
    _Exit(1);
  }
  auto *l = (const char *) (uintptr_t) layout;  // AssetsLayout: three paths of 512 bytes first
  dprintf(console, "ok   files in %s, %.0f ms\n", l, emscripten_get_now() - t0);
  // A log listener makes the engine collect its output; any harmless function of the library will do.
  uint64_t listener[3] = {0, 0, ecv_sym(lib, "OpenSSL_version_num")};
  uint64_t vm = call("ruby_interpreter_create", {P("."), P(l), P(l + 1024), P(listener)});
  struct { const char *what, *code, *want; } scripts[] = {
      {"version", "RUBY_VERSION", "3.0.7"},
      {"fibers", "f = Fiber.new { 3.times { |i| Fiber.yield i }; :end }; 4.times.map { f.resume }.inspect", "[0, 1, 2, :end]"},
      {"fibers in a thread", "Thread.new { f = Fiber.new { 100.times { |i| Fiber.yield i }; 0 }; 101.times.sum { f.resume } }.value", "4950"},
      {"printing", "puts 'x' * 100_000; $stderr.puts 'y'; 1", "1"},
      {"standard library", "require 'json'; require 'set'; JSON.parse('{\"a\": [1, 2.5]}').to_a.inspect", "[[\"a\", [1, 2.5]]]"},
      {"the game library", "require 'LiteRGSS'; LiteRGSS::Color.new(1, 2, 3, 4).green", "2"},
  };
  for (auto &s : scripts) {
    std::string code = "r = begin; (" + std::string(s.code) + ").to_s; rescue Exception => e; \"#{e.class}: #{e.message}\"; end\n"
                       "File.write('/tmp/out.new', r); File.rename('/tmp/out.new', '/tmp/out')\n";
    unlink("/tmp/out");
    t0 = emscripten_get_now();
    uint64_t script = call("ruby_script_create_from_content", {P(code.c_str()), code.size()});
    int r = (int) call("ruby_interpreter_enqueue", {vm, script, 0, 0});
    std::string got = r ? "enqueue: " + std::to_string(r) : "no answer";
    for (int i = 0; !r && i < 3000; i++, usleep(10000))
      if (FILE *f = fopen("/tmp/out", "r")) {
        char b[4096];
        got.assign(b, fread(b, 1, sizeof b, f));
        fclose(f);
        break;
      }
    bool ok = got == s.want;
    failed += !ok;
    dprintf(console, "%s %s: %s (%.0f ms)\n", ok ? "ok  " : "FAIL", s.what, got.substr(0, 300).c_str(), emscripten_get_now() - t0);
  }
  dprintf(console, "%d failed\n", failed);
}

int main(int argc, char **argv) {
  ecv_load(&cxx_desc);
  lib = ecv_load(&ecv_rgss_runtime_desc);
  printf("loaded, %s\n", (const char *) (uintptr_t) call("OpenSSL_version", {0}));
  fflush(stdout);
  if (argc > 1 && !strcmp(argv[1], "vm")) {
    vm_tests();
    emscripten_force_exit(failed != 0);
  }
  crypto();
  zlib();
  // On a thread the runtime made, as the engine's own are: the first one cannot change stacks.
  pthread_t t;
  ecv_thread_create(&t, nullptr, [](void *) -> void * { return ruby_tests(), nullptr; }, nullptr);
  pthread_join(t, nullptr);
  printf("%d failed\n", failed);
  fflush(stdout);
  emscripten_force_exit(failed != 0);  // _Exit from a worker leaves Node running while others live
}
