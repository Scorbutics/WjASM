// SQLCipher (SQLite and OpenSSL 3), the shipped arm64 library against its translation: the same calls, printed the same
// way, compared by real.sh.   sqlciphertest LIB.so DIR [FILE]   FILE: an encrypted database the other side made, to read;
// one for it is left in DIR/exchange.db
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "real.h"

static std::string dir;
static std::string hex(const void *p, size_t n) {
  std::string s;
  char t[3];
  for (size_t i = 0; i < n; i++) snprintf(t, 3, "%02x", ((const uint8_t *) p)[i]), s += t;
  return s;
}
static void line(const std::string &what, const std::string &value) {
  printf("%s: %s\n", what.c_str(), value.c_str());
  fflush(stdout);
}
static const char *str(uint64_t p) { return p ? (const char *) (uintptr_t) p : "(null)"; }
struct Hash {
  uint64_t h = 0xcbf29ce484222325ull;
  void add(const void *p, size_t n) {
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *) p)[i]) * 1099511628211ull;
  }
  std::string text() const { return hex(&h, 8); }
};
static std::vector<uint8_t> noise(size_t n, uint32_t seed) {
  std::vector<uint8_t> v(n);
  for (auto &b : v) seed = seed * 1664525 + 1013904223, b = (uint8_t) (seed >> 24);
  return v;
}

// ---- OpenSSL ----

static void digests() {
  auto in = noise(70000, 1);
  for (const char *name : {"md5", "sha1", "sha224", "sha256", "sha384", "sha512", "sha512-256", "sha3-224", "sha3-256", "sha3-384",
                           "sha3-512", "ripemd160", "blake2b512", "blake2s256", "sm3"}) {
    uint64_t md = real_call("EVP_get_digestbyname", {P(name)});
    if (!md) {
      line(name, "not there");
      continue;
    }
    Hash all;
    uint8_t out[64];
    unsigned n = 0;
    // Every length around the block sizes, at different alignments, and long ones for the wide loops.
    for (size_t len = 0; len < 600; len++) {
      uint64_t ok = real_call("EVP_Digest", {P(in.data() + len % 17), len, P(out), P(&n), md, 0});
      all.add(&ok, 4), all.add(out, n);
    }
    real_call("EVP_Digest", {P(in.data()), in.size(), P(out), P(&n), md, 0});
    line(name, all.text() + " " + hex(out, n));
  }
  uint8_t out[64];
  unsigned n = 0;
  Hash macs;
  for (size_t k = 1; k < 200; k += 7) {
    real_call("HMAC", {real_call("EVP_sha512", {}), P(in.data()), k, P(in.data() + k), 3 * k, P(out), P(&n)});
    macs.add(out, n);
  }
  line("hmac-sha512", macs.text());
}

static void ciphers() {
  auto in = noise(5100, 2), key = noise(64, 3), iv = noise(16, 4);
  for (const char *name : {"aes-128-ecb", "aes-128-cbc", "aes-192-cbc", "aes-256-cbc", "aes-128-ctr", "aes-256-ctr", "aes-256-cfb",
                           "aes-128-cfb8", "aes-256-ofb", "aes-128-gcm", "aes-192-gcm", "aes-256-gcm", "aes-128-ccm", "aes-256-xts",
                           "aes-128-ocb", "chacha20", "chacha20-poly1305", "des-ede3-cbc", "camellia-256-cbc", "aria-256-cbc", "sm4-cbc"}) {
    uint64_t c = real_call("EVP_get_cipherbyname", {P(name)});
    if (!c) {
      line(name, "not there");
      continue;
    }
    bool aead = strstr(name, "gcm") || strstr(name, "poly") || strstr(name, "ocb"), ccm = strstr(name, "ccm");
    Hash text, sizes, tags;
    int back = 0, count = 0, good = 0;
    for (size_t len : {1, 15, 16, 17, 31, 32, 33, 47, 48, 64, 65, 100, 127, 128, 129, 191, 192, 255, 256, 257, 400, 511, 512, 513, 1000, 4096, 4999}) {
      if (strstr(name, "xts") && len < 16) continue;
      std::vector<uint8_t> e(len + 64), d(len + 64);
      uint8_t tag[16] = {};
      int n = 0, m = 0, r = 0;
      for (int enc = 1; enc >= 0; enc--) {
        uint64_t ctx = real_call("EVP_CIPHER_CTX_new", {});
        int q = 0;
        r += (int) real_call("EVP_CipherInit_ex", {ctx, c, 0, 0, 0, (uint64_t) enc});
        if (ccm) real_call("EVP_CIPHER_CTX_ctrl", {ctx, 0x11, 16, enc ? 0 : P(tag)});
        r += (int) real_call("EVP_CipherInit_ex", {ctx, 0, 0, P(key.data()), P(iv.data()), (uint64_t) enc});
        if (ccm) real_call("EVP_CipherUpdate", {ctx, 0, P(&q), 0, enc ? len : (uint64_t) n});
        if (aead || ccm) real_call("EVP_CipherUpdate", {ctx, 0, P(&q), P(in.data() + 7), 13});
        uint8_t *to = enc ? e.data() : d.data();
        const uint8_t *from = enc ? in.data() + len % 5 : e.data();
        size_t left = enc ? len : n;
        int done = 0;
        // In two pieces where the mode allows it, so that partial blocks are kept between the calls.
        size_t cut = ccm || strstr(name, "xts") ? left : left / 3;
        if (cut) r += (int) real_call("EVP_CipherUpdate", {ctx, P(to), P(&q), P(from), cut}), done += q;
        if (left - cut) r += (int) real_call("EVP_CipherUpdate", {ctx, P(to + done), P(&q), P(from + cut), left - cut}), done += q;
        if (aead && !enc) real_call("EVP_CIPHER_CTX_ctrl", {ctx, 0x11, 16, P(tag)});
        q = 0;
        if (!ccm || enc) r += (int) real_call("EVP_CipherFinal_ex", {ctx, P(to + done), P(&q)});
        done += q;
        if ((aead || ccm) && enc) real_call("EVP_CIPHER_CTX_ctrl", {ctx, 0x10, 16, P(tag)});
        real_call("EVP_CIPHER_CTX_free", {ctx});
        (enc ? n : m) = done;
      }
      text.add(e.data(), n), sizes.add(&n, 4), tags.add(tag, 16), good += r;
      count++;
      back += m == (int) len && !memcmp(d.data(), in.data() + len % 5, len);
    }
    line(name, text.text() + " sizes " + sizes.text() + " tags " + tags.text() + " calls " + std::to_string(good) + " restored " + std::to_string(back) + " of " + std::to_string(count));
  }
}

static void public_keys() {
  uint64_t ctx = real_call("BN_CTX_new", {});
  auto num = [&](const char *h) {
    uint64_t b = 0;
    real_call("BN_hex2bn", {P(&b), P(h)});
    return b;
  };
  std::string big[4];
  for (int i = 0; i < 4; i++) big[i] = hex(noise(256, 10 + i).data(), i < 3 ? 256 : 40);
  uint64_t a = num(big[0].c_str()), b = num(big[1].c_str()), m = num((big[2] + "01").c_str()), s = num(big[3].c_str()), r = real_call("BN_new", {});
  auto show = [&](const char *what, uint64_t ok) {
    const char *h = str(real_call("BN_bn2hex", {r}));
    Hash x;
    x.add(h, strlen(h));
    line(what, std::to_string((int) ok) + " " + x.text() + " " + std::string(h).substr(0, 40));
  };
  show("bn mul", real_call("BN_mul", {r, a, b, ctx}));
  show("bn sqr", real_call("BN_sqr", {r, a, ctx}));
  show("bn div", real_call("BN_div", {r, 0, a, s, ctx}));
  show("bn mod_exp", real_call("BN_mod_exp", {r, a, b, m, ctx}));
  show("bn mod_inverse", real_call("BN_mod_inverse", {r, a, m, ctx}) != 0);
  show("bn gcd", real_call("BN_gcd", {r, a, b, ctx}));
  for (int nid : {713, 415, 715, 716, 714, 927}) {  // P-224, P-256, P-384, P-521, secp256k1, brainpoolP256r1
    uint64_t g = real_call("EC_GROUP_new_by_curve_name", {(uint64_t) nid});
    if (!g) {
      line("curve " + std::to_string(nid), "not there");
      continue;
    }
    uint64_t p = real_call("EC_POINT_new", {g}), q = real_call("EC_POINT_new", {g});
    int k = (int) real_call("EC_POINT_mul", {g, p, s, 0, 0, ctx});
    k += (int) real_call("EC_POINT_mul", {g, q, 0, p, b, ctx});
    k += (int) real_call("EC_POINT_is_on_curve", {g, q, ctx});
    uint8_t at[200];
    size_t n = (size_t) real_call("EC_POINT_point2oct", {g, q, 4, P(at), sizeof at, ctx});
    line("curve " + std::to_string(nid), std::to_string(k) + " " + hex(at, n));
  }
  auto seed = noise(57, 20), msg = noise(333, 21);
  for (int nid : {1087, 1088}) {  // Ed25519, Ed448: their signatures have no random part
    uint64_t k = real_call("EVP_PKEY_new_raw_private_key", {(uint64_t) nid, 0, P(seed.data()), (uint64_t) (nid == 1087 ? 32 : 57)});
    uint8_t sig[128];
    uint64_t n = sizeof sig, c = real_call("EVP_MD_CTX_new", {}), v = real_call("EVP_MD_CTX_new", {});
    real_call("EVP_DigestSignInit", {c, 0, 0, 0, k});
    int ok = (int) real_call("EVP_DigestSign", {c, P(sig), P(&n), P(msg.data()), msg.size()});
    real_call("EVP_DigestVerifyInit", {v, 0, 0, 0, k});
    int good = (int) real_call("EVP_DigestVerify", {v, P(sig), n, P(msg.data()), msg.size()});
    line("signature " + std::to_string(nid), std::to_string(ok) + std::to_string(good) + " " + hex(sig, n));
  }
  for (int nid : {1034, 1035}) {  // X25519, X448: the public key
    uint64_t k = real_call("EVP_PKEY_new_raw_private_key", {(uint64_t) nid, 0, P(seed.data()), (uint64_t) (nid == 1034 ? 32 : 56)});
    uint8_t pub[64];
    uint64_t n = sizeof pub;
    real_call("EVP_PKEY_get_raw_public_key", {k, P(pub), P(&n)});
    line("public key " + std::to_string(nid), hex(pub, n));
  }
}

// ---- SQLite and SQLCipher ----

struct Db {
  uint64_t h = 0;
  explicit Db(const std::string &file) {
    int r = (int) real_call("sqlite3_open_v2", {P(file.c_str()), P(&h), 2 | 4 | 0x10000, 0});
    if (r) printf("open: %d\n", r);
  }
  ~Db() {
    int r = (int) real_call("sqlite3_close", {h});
    if (r) printf("close: %d\n", r);
  }
  // All rows of one or more statements: values with their types, doubles by their bits too.
  std::string run(const std::string &sql, size_t most = 400) {
    std::string out;
    const char *at = sql.c_str();
    while (*at) {
      uint64_t st = 0, tail = 0;
      int r = (int) real_call("sqlite3_prepare_v2", {h, P(at), ~0ull >> 32, P(&st), P(&tail)});
      if (r) return out + "error " + std::to_string(r) + " " + str(real_call("sqlite3_errmsg", {h}));
      at = (const char *) (uintptr_t) tail;
      if (!st) continue;
      while ((r = (int) real_call("sqlite3_step", {st})) == 100) {
        for (int i = 0, n = (int) real_call("sqlite3_column_count", {st}); i < n; i++) {
          uint64_t c = (uint64_t) i;
          int type = (int) real_call("sqlite3_column_type", {st, c});
          if (type == 2) {
            double d;
            real_call("sqlite3_column_double", {st, c}, {}, &d);
            uint64_t bits;
            memcpy(&bits, &d, 8);
            char t[24];
            snprintf(t, sizeof t, "%016llx=", (unsigned long long) bits);
            out += t;
          }
          if (type == 4) {
            uint64_t p = real_call("sqlite3_column_blob", {st, c});
            out += "x" + hex((const void *) (uintptr_t) p, (int) real_call("sqlite3_column_bytes", {st, c}));
          } else {
            out += type == 5 ? "null" : str(real_call("sqlite3_column_text", {st, c}));
          }
          out += i + 1 < n ? "," : ";";
        }
      }
      if (r != 101) out += "step " + std::to_string(r) + " " + str(real_call("sqlite3_errmsg", {h})) + ";";
      real_call("sqlite3_finalize", {st});
    }
    if (out.size() <= most) return out;
    Hash x;
    x.add(out.data(), out.size());
    return std::to_string(out.size()) + " bytes " + x.text() + " " + out.substr(0, 80);
  }
  int key(const char *k) { return (int) real_call("sqlite3_key", {h, P(k), strlen(k)}); }
};
static std::string fresh(const char *name) {
  std::string f = dir + "/" + name;
  for (const char *e : {"", "-wal", "-shm", "-journal"}) unlink((f + e).c_str());
  return f;
}
static const char *FAST = "PRAGMA kdf_iter=4000;";

static void sql() {
  Db d(":memory:");
  auto q = [&](const char *what, const std::string &s) { line(what, d.run(s)); };
  q("integers", "SELECT 9223372036854775807, -9223372036854775808, 7/2, -7/2, -7%3, 1<<62, ~5, 5&3, 5|3, 9223372036854775807+1, abs(-4), 17%0");
  q("floats", "SELECT 0.1+0.2, 1.0/3, 1e308*10, -1e308*10, 2.5e-324, 123456789.123456789, round(2.5), round(-2.567,2), 1e15+0.3, 5e-5");
  q("math", "SELECT sin(1), cos(1), tan(1), asin(.5), acos(.5), atan(2), atan2(1,-2), sinh(1), exp(1), ln(10), log2(10), log10(7), sqrt(2), pow(2.5,3.5), "
            "ceil(1.2), floor(-1.2), trunc(-1.7), mod(7.5,2), degrees(1), radians(90)");
  q("casts", "SELECT CAST('12abc' AS INTEGER), CAST('1.5e3x' AS REAL), CAST(1e19 AS INTEGER), CAST(x'313233' AS TEXT), CAST(-0.0 AS TEXT), CAST('0x10' AS INTEGER), 0x7fff");
  q("text", "SELECT upper('abcé'), substr('hello',-3,2), replace('a-b-c','-','+'), trim('  x '), instr('hello','ll'), hex('é'), unicode('é'), char(233,8364), length('日本語'), quote('it''s'), quote(x'00ff')");
  q("printf", "SELECT printf('%08.3f|%-6d|%+d|%x|%e|%g|%s|%,d|%.15g|%!.20g', 3.14159, 42, 7, 255, 12345.678, 0.0001, 'x', 1234567, 0.1, 0.1)");
  q("like", "SELECT 'Hello' LIKE 'h%o', 'Hello' GLOB 'H*', 'a_b' LIKE 'a\\_b' ESCAPE '\\', 'abc' BETWEEN 'abb' AND 'abd', NULL IS NULL, coalesce(NULL,2)");
  q("dates", "SELECT date('2024-02-29','+1 year'), julianday('2000-01-01 12:00'), strftime('%Y-%j %W %H:%M:%f','2021-12-14 15:16:17.891'), datetime(1700000000,'unixepoch'), unixepoch('1969-07-20')");
  q("json", "SELECT json('{\"a\":[1,2.5,{\"b\":null}]}'), json_extract('{\"a\":[1,2.5]}','$.a[1]'), json_group_array(value*2) FROM json_each('[1,2,3]')");
  q("schema", "CREATE TABLE t(id INTEGER PRIMARY KEY, n INTEGER, f REAL, s TEXT, b BLOB); CREATE INDEX t_n ON t(n, s); CREATE TABLE log(what TEXT, id INTEGER);"
              "CREATE TRIGGER tr AFTER UPDATE ON t BEGIN INSERT INTO log VALUES('upd', new.id); END; CREATE VIEW v AS SELECT n%10 AS g, count(*) AS c FROM t GROUP BY g;");
  q("insert", "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<20000) INSERT INTO t SELECT i, (i*7919)%10007, i*0.37/7, printf('row-%05d',(i*31)%20000), "
              "CASE i%5 WHEN 0 THEN NULL ELSE CAST(printf('%x',i*i) AS BLOB) END FROM c; SELECT changes(), count(*), sum(n), total(f), avg(f) FROM t");
  q("all rows", "SELECT * FROM t ORDER BY s, id DESC");
  q("join", "SELECT a.id, b.id, a.f*b.f FROM t a JOIN t b ON a.n=b.n AND a.id<b.id WHERE a.n<300 ORDER BY 3 DESC, 1 LIMIT 500");
  q("window", "SELECT id, sum(f) OVER (PARTITION BY n%7 ORDER BY id ROWS 3 PRECEDING), rank() OVER (ORDER BY n%50), ntile(4) OVER (ORDER BY id) FROM t WHERE id<400");
  q("grouping", "SELECT g, c FROM v ORDER BY c DESC, g; SELECT n%3, max(s), min(f), group_concat(id) FROM t WHERE id<50 GROUP BY 1 HAVING count(*)>2");
  q("update", "UPDATE t SET f=f*1.5, s=s||'!' WHERE n%13=5; SELECT changes(), (SELECT count(*) FROM log), total(f) FROM t; DELETE FROM t WHERE id%3=0; SELECT count(*), total(f) FROM t");
  q("rollback", "BEGIN; DELETE FROM t; SELECT count(*) FROM t; ROLLBACK; SELECT count(*) FROM t; SAVEPOINT a; UPDATE t SET n=0; ROLLBACK TO a; RELEASE a; SELECT sum(n) FROM t");
  q("recursion", "WITH RECURSIVE f(a,b,k) AS (SELECT 0,1,0 UNION ALL SELECT b,a+b,k+1 FROM f WHERE k<90) SELECT max(a) FROM f");
  q("full text", "CREATE VIRTUAL TABLE doc USING fts5(body); INSERT INTO doc SELECT s||' word'||(n%97)||' common' FROM t; SELECT count(*) FROM doc WHERE doc MATCH 'word13 AND common'; "
                 "SELECT highlight(doc,0,'[',']'), bm25(doc) FROM doc WHERE doc MATCH 'word42' ORDER BY rank, rowid LIMIT 5");
  q("r-tree", "CREATE VIRTUAL TABLE rt USING rtree(id,x0,x1,y0,y1); INSERT INTO rt SELECT id, n, n+5, f, f+2 FROM t; SELECT count(*), sum(id) FROM rt WHERE x0>100 AND x1<900 AND y0>50");
  q("errors", "INSERT INTO t(id) VALUES(1)");
  q("syntax", "SELEC 1");
  q("options", "SELECT count(*)>10 FROM pragma_compile_options; PRAGMA integrity_check");

  // Bound values, through the C interface.
  uint64_t st = 0;
  real_call("sqlite3_prepare_v2", {d.h, P("SELECT ?1*2, ?2+1, ?3||'x', length(?4)"), ~0ull >> 32, P(&st), 0});
  real_call("sqlite3_bind_double", {st, 1}, {1.0 / 7});
  real_call("sqlite3_bind_int64", {st, 2, 1ull << 53});
  real_call("sqlite3_bind_text", {st, 3, P("bound"), 5, ~0ull});
  real_call("sqlite3_bind_blob", {st, 4, P("\0\1\2"), 3, ~0ull});
  int r = (int) real_call("sqlite3_step", {st});
  double v;
  real_call("sqlite3_column_double", {st, 0}, {}, &v);
  char t[160];
  snprintf(t, sizeof t, "%d %a %lld %s %d", r, v, (long long) real_call("sqlite3_column_int64", {st, 1}), str(real_call("sqlite3_column_text", {st, 2})),
           (int) real_call("sqlite3_column_int", {st, 3}));
  line("bound", t);
  real_call("sqlite3_finalize", {st});
}

static const char *FILL = "CREATE TABLE IF NOT EXISTS t(id INTEGER PRIMARY KEY, s TEXT, f REAL); WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM c WHERE i<3000) "
                          "INSERT INTO t(s,f) SELECT printf('secret %d',i*i), i/9.0 FROM c;";
static const char *READ = "SELECT count(*), sum(length(s)), total(f) FROM t; SELECT * FROM t ORDER BY id; PRAGMA integrity_check; PRAGMA cipher_integrity_check;";
static bool contains(const std::string &file, const char *text) {
  std::string all;
  if (FILE *f = fopen(file.c_str(), "rb")) {
    char b[4096];
    for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) all.append(b, n);
    fclose(f);
  }
  return all.empty() || all.find(text) != std::string::npos;
}

static void encrypted(const char *other) {
  std::string f = fresh("a.db");
  {
    Db d(f);
    line("key", std::to_string(d.key("open sesame")) + " " + d.run(FAST));
    line("fill", d.run(FILL));
    line("read", d.run(READ));
    line("wal", d.run("PRAGMA journal_mode=WAL; INSERT INTO t(s) VALUES('in the wal'); PRAGMA wal_checkpoint(TRUNCATE); SELECT s FROM t WHERE f IS NULL; PRAGMA journal_mode=DELETE"));
    line("mapped", d.run("PRAGMA mmap_size=1000000; UPDATE t SET s='changed' WHERE id=7; SELECT s FROM t WHERE id=7; PRAGMA cipher_integrity_check"));
  }
  line("plain text in the file", contains(f, "SQLite format") || contains(f, "secret") ? "yes" : "no");
  {
    Db d(f);
    d.key("wrong");
    d.run(FAST);
    line("wrong key", d.run("SELECT count(*) FROM t"));
  }
  {
    Db d(f);
    d.key("open sesame");
    d.run(FAST);
    line("reopened", d.run(READ));
    line("rekey", std::to_string((int) real_call("sqlite3_rekey", {d.h, P("another"), 7})) + " " + d.run("SELECT count(*) FROM t; VACUUM; PRAGMA integrity_check"));
  }
  {
    Db d(f);
    d.key("another");
    d.run(FAST);
    line("after rekey", d.run(READ));
  }
  {  // a fixed salt and raw key; then the older formats' settings
    Db d(fresh("raw.db"));
    line("raw key", std::to_string(d.key("x'2DD29CA851E7B56E4697B0E1F08507293D761A05CE4D1B628663F411A8086D9901020304050607080910111213141516'")) + d.run(FILL) +
                        d.run("PRAGMA cipher_salt; SELECT total(f) FROM t"));
  }
  for (int v = 1; v <= 4; v++) {
    Db d(fresh("old.db"));
    d.key("legacy");
    line("compatibility " + std::to_string(v), d.run("PRAGMA cipher_compatibility=" + std::to_string(v) + "; PRAGMA kdf_iter=2000;" + FILL + "SELECT count(*), total(f) FROM t; PRAGMA cipher_page_size; PRAGMA cipher_hmac_algorithm"));
  }
  {  // all settings as shipped, for the other side to read
    Db d(fresh("exchange.db"));
    d.key("both sides");
    line("exchange", d.run(FILL) + d.run("PRAGMA kdf_iter; PRAGMA cipher_page_size"));
  }
  if (other) {
    Db d(other);
    d.key("both sides");
    line("the other side's file", d.run(READ));
  }
}

static void *writer(void *a) {
  long me = (long) (intptr_t) a;
  Db d(dir + "/shared.db");
  d.key("threads");
  d.run(std::string(FAST) + "PRAGMA busy_timeout=60000; PRAGMA synchronous=OFF;");
  for (int i = 0; i < 25; i++) {
    std::string s = d.run("BEGIN IMMEDIATE; INSERT INTO w SELECT " + std::to_string(me) + ", value*" + std::to_string(i) + " FROM json_each('[1,2,3,4,5]'); COMMIT;");
    if (!s.empty()) printf("thread %ld: %s\n", me, s.c_str());
  }
  return nullptr;
}
static void threads() {
  Db d(fresh("shared.db"));
  d.key("threads");
  d.run(std::string(FAST) + "PRAGMA busy_timeout=60000; CREATE TABLE w(who INTEGER, n INTEGER);");
  pthread_t t[4];
  for (long i = 0; i < 4; i++) pthread_create(&t[i], nullptr, writer, (void *) (intptr_t) i);
  for (auto &x : t) pthread_join(x, nullptr);
  line("four writers", d.run("SELECT who, count(*), sum(n) FROM w GROUP BY who; PRAGMA integrity_check"));
}

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  dir = argv[2];
  mkdir(dir.c_str(), 0700);
  real_load(argv[1]);
  line("OpenSSL", str(real_call("OpenSSL_version", {0})));
  line("SQLite", str(real_call("sqlite3_libversion", {})));
  digests();
  ciphers();
  public_keys();
  sql();
  encrypted(argc > 3 ? argv[3] : nullptr);
  threads();
  line("end", "");
  real_exit(0);
}
