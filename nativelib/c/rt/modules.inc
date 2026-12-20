// Translated libraries that are modules of their own (nativelib/c/module.sh), loaded while the program runs: modules.js.
// Built with -DECV_MODULES. All calls into a library go through dispatch(): a thread that has not met a module yet attaches
// it there. A library throws nothing itself (ecv_guard and ecv_resume do), so no exception tag is shared.
extern "C" {
void ecv_module_attach(const uint8_t *bytes, size_t size, void *mem, int table, int slots, int first, int parent_table,
                       void *parent_mem);
void *ecv_module_symbol(int table, void *mem, const char *name);
int ecv_module_table_end(void);
int ecv_modules_here(void);
int ecv_module_prefix(int table, char *prefix, int size);
}
struct Module {
  const uint8_t *bytes;  // kept: each thread compiles it (V8 shares the code between them)
  size_t size;
  uint8_t *mem;
  int table, slots;
  int parent;  // a cold module (tools/pieces.cpp): its main module, whose variables it uses; else -1
};
#ifdef ECV_JIT
#define ECV_MAX_MODULES 16384  // (each function the JIT translates is one)
#else
#define ECV_MAX_MODULES 256
#endif
static Module modules[ECV_MAX_MODULES];  // a thread reads those below module_count without a lock
static std::atomic<int> module_count{0};
static std::mutex module_lock;
static thread_local int modules_here;
// ECV_TABLE_SLOTS: the program's table leaves the indices below it free (-sTABLE_BASE) for the modules. Without, they go at
// its end, which is only right if nothing else adds functions to it.

// A module built with ECV_COVERAGE=1 (tools/rebias) counts each function's calls in <prefix>_ecv_cov. Every 10 s, the
// functions called so far go to stderr: lines "ecv-coverage NAME DUMP OFFSET:CALLS ...", offsets from the library's start.
struct Coverage {
  const char *name;
  const uint64_t *calls, *vmas;
  uint64_t link;
};
static Coverage coverages[256];
static std::atomic<int> coverage_count{0};
static std::atomic<int64_t> coverage_last{0};

static void coverage_print() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  int64_t last = coverage_last.load(), now = ts.tv_sec;
  if ((now >= last && now - last < 10) || !coverage_last.compare_exchange_strong(last, now)) return;  // (a snapshot's clock: earlier)
  static std::atomic<int> dumps{0};
  const int dump = ++dumps;
  // Short lines: a host may cut long ones (a browser console's).
  for (int k = 0; k < coverage_count.load(); k++) {
    const Coverage &c = coverages[k];
    const std::string head = std::string("ecv-coverage ") + c.name + " " + std::to_string(dump);
    std::string line = head;
    char item[48];
    for (size_t i = 0; c.vmas[i]; i++) {
      if (!c.calls[i]) continue;
      snprintf(item, sizeof item, " %llx:%llu", (unsigned long long) (c.vmas[i] - c.link), (unsigned long long) c.calls[i]);
      line += item;
      if (line.size() > 250) fprintf(stderr, "%s\n", line.c_str()), line = head;
    }
    if (line.size() > head.size()) fprintf(stderr, "%s\n", line.c_str());
  }
}

static void attach_modules() {
  for (const int n = module_count; modules_here < n; modules_here++) {
    const Module &m = modules[modules_here];
    const Module *up = m.parent < 0 ? nullptr : &modules[m.parent];
    ecv_module_attach(m.bytes, m.size, m.mem, m.table, m.slots, false, up ? up->table : 0, up ? up->mem : nullptr);
  }
}
static inline void need_modules() {
  if (__builtin_expect(modules_here != module_count.load(std::memory_order_acquire), 0)) attach_modules();
  static thread_local unsigned calls;
  if (__builtin_expect(coverage_count.load(std::memory_order_relaxed) != 0, 0) && !(++calls & 65535)) coverage_print();
}

// At each call from the host: memory that comes from a snapshot says this thread has the modules, its new JS context not.
static inline void count_modules() {
  if (module_count.load(std::memory_order_relaxed)) modules_here = ecv_modules_here();
}

static uint32_t uleb(const uint8_t *&p) {
  uint32_t v = 0;
  for (int shift = 0;; shift += 7) {
    v |= (uint32_t) (*p & 0x7f) << shift;
    if (!(*p++ & 0x80)) return v;
  }
}

// A module's custom section NAME (its contents after the name), or null.
static const uint8_t *custom_section(const uint8_t *bytes, size_t size, const char *name, uint32_t &len) {
  const size_t n = strlen(name);
  for (const uint8_t *p = bytes + 8, *end = bytes + size; p < end;) {
    const uint8_t id = *p++;
    uint32_t l = uleb(p);
    if (l > (size_t) (end - p)) break;
    const uint8_t *q = p;
    if (id == 0 && uleb(q) == n && !memcmp(q, name, n)) {
      len = l - (uint32_t) (q + n - p);
      return q + n;
    }
    p += l;
  }
  return nullptr;
}

// stamp.py's so_hash.
static uint64_t module_hash(const uint8_t *p, size_t size) {
  const size_t padded = (size + 7) & ~(size_t) 7;
  uint64_t h = padded ^ 0x6a09e667f3bcc908ull;
  for (size_t i = 0; i < padded; i += 8) {
    uint64_t w = 0;
    memcpy(&w, p + i, std::min<size_t>(8, size - i));
    h = (h ^ w) * 0x9e3779b97f4a7c15ull;
    h ^= h >> 29;
  }
  return h;
}

// Puts a module in the memory and the table, and on this thread. The caller holds module_lock.
static int add_module(const uint8_t *bytes, size_t size, const char *name, int parent) {
  const int n = module_count;
  if (n == ECV_MAX_MODULES) die("%s: too many modules", name);
  // "dylink.0", the module's first section: subsection 1 has the memory and the table it wants.
  const uint8_t *p = bytes + 8;
  if (size < 32 || memcmp(bytes, "\0asm\1\0\0\0", 8) || *p++ != 0) die("%s: not a module of a translated library", name);
  const uint32_t section = uleb(p);
  const uint8_t *end = p + section;
  const uint32_t len = uleb(p);
  if (end > bytes + size || len != 8 || memcmp(p, "dylink.0", 8)) die("%s: not a relocatable module", name);
  p += len;
  uint32_t mem_size = 0, mem_align = 0, slots = 0;
  while (p < end) {
    const uint8_t kind = *p++;
    const uint32_t sub = uleb(p);
    const uint8_t *next = p + sub;
    if (kind == 1) mem_size = uleb(p), mem_align = uleb(p), slots = uleb(p);
    p = next;
  }
  if (!mem_size) die("%s: the module names no memory", name);
  Module &m = modules[n];
  m.bytes = bytes, m.size = size, m.slots = (int) slots, m.parent = parent;
  const size_t align = std::max<size_t>(16, (size_t) 1 << mem_align), total = (mem_size + align - 1) & ~(align - 1);
  m.mem = (uint8_t *) aligned_alloc(align, total);
  if (!m.mem) die("%s: no memory for the module (%zu bytes)", name, total);
  memset(m.mem, 0, total);
  const int after = n ? modules[n - 1].table + modules[n - 1].slots : 1;
#ifdef ECV_TABLE_SLOTS
  m.table = after;
  if (m.table + m.slots > ECV_TABLE_SLOTS) die("%s: no room in the function table (%d functions, %d left)", name, m.slots, ECV_TABLE_SLOTS - m.table);
#else
  m.table = std::max(after, ecv_module_table_end());
#endif
  const Module *up = parent < 0 ? nullptr : &modules[parent];
  ecv_module_attach(bytes, size, m.mem, m.table, m.slots, true, up ? up->table : 0, up ? up->mem : nullptr);
  return n;
}

// A library's cold module (tools/pieces.cpp), loaded at the first call of one of its functions.
struct Cold {
  const ecv_desc *d;
  std::string path, prefix;
  int main;  // the main module
  std::atomic<bool> loaded{false};
};
static std::vector<Cold *> colds;  // grows under module_lock; read under it

static const uint8_t *read_whole(const char *path, size_t &size) {
  FILE *f = fopen(path, "rb");
  if (!f) return nullptr;
  fseek(f, 0, SEEK_END);
  size = (size_t) ftell(f);
  rewind(f);
  auto *b = (uint8_t *) malloc(size ? size : 1);
  if (!b || fread(b, 1, size, f) != size) die("%s: cannot be read", path);
  fclose(f);
  return b;
}

// The functions of l's cold module, in the place of the null pointers of its table. False: l has none to load.
static bool load_cold(ecv_lib *l, const ecv_desc *d, std::vector<std::pair<uint64_t, EcvFunc>> &funcs) {
  Cold *c = nullptr;
  {
    std::lock_guard<std::mutex> g(module_lock);
    for (Cold *k : colds)
      if (k->d == d) c = k;
    if (!c || c->loaded) return false;
    attach_modules();  // (this thread's count is the program's before it adds one)
    size_t size;
    const uint8_t *bytes = read_whole(c->path.c_str(), size);
    if (!bytes) die("%s: is not there, and %s needs it", c->path.c_str(), d->name);
    uint32_t len;
    const uint8_t *main_hash = custom_section(bytes, size, "ecv.main", len);
    const Module &mm = modules[c->main];
    uint64_t want;
    if (!main_hash || len != 8) die("%s: not the cold module of a library (tools/pieces.cpp)", c->path.c_str());
    memcpy(&want, main_hash, 8);
    if (module_hash(mm.bytes, mm.size) != want) die("%s: made with another %s.wasm: translate it again", c->path.c_str(), d->name);
    const int n = add_module(bytes, size, c->path.c_str(), c->main);
    const Module &m = modules[n];
    auto *vmas = (const uint64_t *) ecv_module_symbol(m.table, m.mem, (c->prefix + "_ecv_cold_vmas").c_str());
    auto *ptrs = (EcvFunc const *) ecv_module_symbol(m.table, m.mem, (c->prefix + "_ecv_cold_ptrs").c_str());
    if (!vmas || !ptrs) die("%s: has no %s_ecv_cold_vmas", c->path.c_str(), c->prefix.c_str());
    modules_here = n + 1;
    module_count.store(n + 1, std::memory_order_release);  // before the pointers: a thread that sees one attaches it
    for (size_t i = 0; vmas[i]; i++) {
      auto it = std::lower_bound(funcs.begin(), funcs.end(), vmas[i], [](auto &a, uint64_t v) { return a.first < v; });
      if (it == funcs.end() || it->first != vmas[i]) die("%s: a function that %s.wasm does not list", c->path.c_str(), d->name);
      __atomic_store_n(&it->second, ptrs[i], __ATOMIC_RELEASE);
    }
    c->loaded = true;
    say("%s: a function outside the profile was called: its cold part loaded (%zu bytes)", d->name, size);
  }
  return true;
}

// so: the .so beside a module whose ELF was left out (stamp.py --image), from which its image is made; cold: the path of
// its cold module, or null.
const ecv_desc *ecv_module_load_with(const uint8_t *bytes, size_t size, const char *name, const uint8_t *so, size_t so_size,
                                     const char *cold) {
  count_modules();
  need_modules();
  std::lock_guard<std::mutex> g(module_lock);
  attach_modules();
  const int n = add_module(bytes, size, name, -1);
  const Module &m = modules[n];

  auto *d = new ecv_desc{};
  d->name = strdup(name);
  char prefix[256];  // the one lift.sh was given
  if (!ecv_module_prefix(m.table, prefix, sizeof prefix)) die("%s: not a module of a translated library", name);
  auto at = [&](const char *what) {
    void *v = ecv_module_symbol(m.table, m.mem, (std::string(prefix) + "_" + what).c_str());
    if (!v) die("%s: the module has no %s_%s", name, prefix, what);
    return v;
  };
  d->base = (uint64_t *) at("base");
  d->elf = (const uint8_t *) at("elf");
  d->elf_size = (const uint64_t *) at("elf_size");
  uint32_t len;
  if (const uint8_t *runs = custom_section(bytes, size, "ecv.elf", len)) {  // the image, from the .so
    if (!so) die("%s: its image is made from the .so, which was not given", name);
    const uint8_t *p = runs, *end = runs + len;
    const uint32_t image_size = uleb(p), count = uleb(p);
    if (image_size != *d->elf_size || so_size > image_size) die("%s: its image is not the size it says", name);
    auto *image = (uint8_t *) aligned_alloc(16, (image_size + 15) & ~15u);
    memcpy(image, so, so_size);
    size_t at_byte = 0;
    for (uint32_t i = 0; i < count; i++) {
      at_byte += uleb(p);
      const uint32_t k = uleb(p);
      if (p + k > end || at_byte + k > image_size) die("%s: a broken ecv.elf section", name);
      memcpy(image + at_byte, p, k);
      p += k, at_byte += k;
    }
    d->elf = image;
  } else if (memcmp(d->elf, "\177ELF", 4)) {
    die("%s: has no image, and no ecv.elf section to make it", name);
  }
  d->link = (const uint64_t *) at("link");
  d->fun_vmas = (const uint64_t *) at("ecv_fun_vmas");
  d->fun_ptrs = (void *const *) at("ecv_fun_ptrs");
  d->nblocks = (const uint64_t *) at("ecv_block_address_array_size");
  d->block_ptrs = (void *const *) at("ecv_block_address_ptrs_array");
  d->block_vmas = (const uint64_t *const *) at("ecv_block_address_vmas_array");
  d->block_sizes = (const uint64_t *) at("ecv_block_address_size_array");
  d->block_fn_vmas = (const uint64_t *) at("ecv_block_address_fn_vma_array");
  if (auto *calls = (const uint64_t *) ecv_module_symbol(m.table, m.mem, (std::string(prefix) + "_ecv_cov").c_str())) {
    const int k = coverage_count;
    if (k < 256) {
      coverages[k] = {d->name, calls, d->fun_vmas, *d->link};
      coverage_count.store(k + 1);
    }
  }
  if (cold) {
    auto *c = new Cold;
    c->d = d, c->path = cold, c->prefix = prefix, c->main = n;
    colds.push_back(c);
  }
  modules_here = n + 1;
  module_count.store(n + 1, std::memory_order_release);
  return d;
}

const ecv_desc *ecv_module_load(const uint8_t *bytes, size_t size, const char *name) {
  return ecv_module_load_with(bytes, size, name, nullptr, 0, nullptr);
}
