// A plain allocator for the static bionic harness under unkernel. bionic's scudo returns heap pointers
// tagged in the top byte (0x02...) and relies on arm64 Top-Byte-Ignore, which every arm64 Linux gives
// user space but kwemu (unkernel 0.3.0) does not implement: the first malloc faults "above TASK_SIZE".
// This replaces malloc and friends (linked with --allow-multiple-definition) with untagged ones: blocks of
// powers of two cut from mmap, freed ones kept in a list per size. One lock for all threads.
#include <errno.h>
#include <sched.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

typedef struct { size_t size; uint32_t class, offset; } Head;  // before the block; offset: to the chunk's start
static uint8_t *cur, *end;
static void* lists[48];
static char lock_word;
static void lock(void) { while (__atomic_test_and_set(&lock_word, __ATOMIC_ACQUIRE)) sched_yield(); }
static void unlock(void) { __atomic_clear(&lock_word, __ATOMIC_RELEASE); }

void* memalign(size_t align, size_t n) {
  if (align < 16) align = 16;
  size_t need = n + align + sizeof(Head);
  if (need < n) { errno = ENOMEM; return NULL; }
  int c = 5;
  while (((size_t)1 << c) < need) c++;
  lock();
  uint8_t* p = lists[c];
  if (p) memcpy(&lists[c], p, sizeof(void*));
  else {
    size_t size = (size_t)1 << c;
    if (!cur || (size_t)(end - cur) < size) {
      size_t chunk = size > (8u << 20) ? size : (8u << 20);
      void* m = mmap(NULL, chunk, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (m == MAP_FAILED) { unlock(); errno = ENOMEM; return NULL; }
      cur = m;
      end = cur + chunk;
    }
    p = cur;
    cur += size;
  }
  unlock();
  uintptr_t a = ((uintptr_t)p + sizeof(Head) + align - 1) & ~(uintptr_t)(align - 1);
  ((Head*)a)[-1] = (Head){n, (uint32_t)c, (uint32_t)(a - (uintptr_t)p)};
  return (void*)a;
}
void* malloc(size_t n) { return memalign(16, n); }
void* calloc(size_t a, size_t b) {
  size_t n;
  if (__builtin_mul_overflow(a, b, &n)) { errno = ENOMEM; return NULL; }
  void* p = malloc(n);
  if (p) memset(p, 0, n);
  return p;
}
void free(void* a) {
  if (!a) return;
  Head h = ((Head*)a)[-1];
  uint8_t* p = (uint8_t*)a - h.offset;
  lock();
  memcpy(p, &lists[h.class], sizeof(void*));
  lists[h.class] = p;
  unlock();
}
size_t malloc_usable_size(const void* p) { return p ? ((const Head*)p)[-1].size : 0; }
void* realloc(void* p, size_t n) {
  void* q = malloc(n);
  if (q && p) { size_t o = malloc_usable_size(p); memcpy(q, p, o < n ? o : n); free(p); }
  return q;
}
int posix_memalign(void** out, size_t align, size_t n) { *out = memalign(align, n); return *out ? 0 : ENOMEM; }
void* aligned_alloc(size_t align, size_t n) { return memalign(align, n); }
void* valloc(size_t n) { return memalign(4096, n); }
void* pvalloc(size_t n) { return memalign(4096, (n + 4095) & ~4095ul); }
