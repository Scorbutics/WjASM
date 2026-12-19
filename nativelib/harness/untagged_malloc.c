// A plain allocator for the static bionic harness under unkernel. bionic's scudo returns heap pointers
// tagged in the top byte (0x02...) and relies on arm64 Top-Byte-Ignore, which every arm64 Linux gives
// user space but kwemu (unkernel 0.3.0) does not implement: the first malloc faults "above TASK_SIZE".
// This replaces malloc and friends (linked with --allow-multiple-definition) with untagged ones: a bump
// allocator over mmap, a size header, free() keeps nothing. Enough for the harness.
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

static uint8_t* cur;
static uint8_t* end;

void* memalign(size_t align, size_t n) {
  if (align < 16) align = 16;
  size_t need = n + align + 16;
  if (!cur || (size_t)(end - cur) < need) {
    size_t chunk = need > (64u << 20) ? need : (64u << 20);
    void* p = mmap(NULL, chunk, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) { errno = ENOMEM; return NULL; }
    cur = (uint8_t*)p;
    end = cur + chunk;
  }
  uintptr_t a = ((uintptr_t)cur + 16 + align - 1) & ~(uintptr_t)(align - 1);
  ((size_t*)a)[-1] = n;
  cur = (uint8_t*)(a + n);
  return (void*)a;
}
void* malloc(size_t n) { return memalign(16, n); }
void* calloc(size_t a, size_t b) { void* p = malloc(a * b); if (p) memset(p, 0, a * b); return p; }
void free(void* p) {}
size_t malloc_usable_size(const void* p) { return p ? ((const size_t*)p)[-1] : 0; }
void* realloc(void* p, size_t n) {
  void* q = malloc(n);
  if (q && p) { size_t o = malloc_usable_size(p); memcpy(q, p, o < n ? o : n); }
  return q;
}
int posix_memalign(void** out, size_t align, size_t n) { *out = memalign(align, n); return *out ? 0 : ENOMEM; }
void* aligned_alloc(size_t align, size_t n) { return memalign(align, n); }
void* valloc(size_t n) { return memalign(4096, n); }
void* pvalloc(size_t n) { return memalign(4096, (n + 4095) & ~4095ul); }
