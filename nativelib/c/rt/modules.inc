// Translated libraries that are modules of their own (nativelib/c/module.sh), loaded while the program runs: modules.js.
// Built with -DECV_MODULES. All calls into a library go through dispatch(): a thread that has not met a module yet attaches
// it there. A library throws nothing itself (ecv_guard and ecv_resume do), so no exception tag is shared.
extern "C" {
void ecv_module_attach(const uint8_t *bytes, size_t size, void *mem, int table, int slots, int first);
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
};
static Module modules[256];  // a thread reads those below module_count without a lock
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
    ecv_module_attach(m.bytes, m.size, m.mem, m.table, m.slots, false);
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

const ecv_desc *ecv_module_load(const uint8_t *bytes, size_t size, const char *name) {
  count_modules();
  need_modules();
  std::lock_guard<std::mutex> g(module_lock);
  const int n = module_count;
  if (n == 256) die("%s: too many modules", name);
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
  m.bytes = bytes, m.size = size, m.slots = (int) slots;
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
  ecv_module_attach(bytes, size, m.mem, m.table, m.slots, true);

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
  modules_here = n + 1;
  module_count.store(n + 1, std::memory_order_release);
  return d;
}
