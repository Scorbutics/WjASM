// The cheapest host<->guest crossing unkernel offers to a JNI bridge: a word in a /dev/shm file, the
// guest spinning on it. The host writes an odd sequence number, the guest answers with seq+1.
// Static arm64 (NDK) with untagged_malloc.c; run by pingpong.mjs.
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
int main(int argc, char** argv) {
  int fd = open(argv[1], O_RDWR);
  if (fd < 0) { perror(argv[1]); return 1; }
  volatile int32_t* w = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (w == MAP_FAILED) { perror("mmap"); return 1; }
  w[1] = 1;  // ready
  for (;;) {
    int32_t s = __atomic_load_n(&w[0], __ATOMIC_ACQUIRE);
    if (s < 0) return 0;
    if (s & 1) __atomic_store_n(&w[0], s + 1, __ATOMIC_RELEASE);
  }
}
