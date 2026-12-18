// Phase 1a: a pthreads program whose state lives in wasm locals (deep
// recursion), shadow stacks, TLS and the heap, snapshotted while its
// threads wait, then continued in a fresh instance.
//   proto            run straight through
//   proto snapshot   take a snapshot once the workers wait
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "snap.h"

#define WORKERS 3
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int ready, go;
static _Thread_local uint32_t tls_counter;
static uint64_t results[WORKERS];
static uint32_t* heap_table;

static void wait_for_go(void) {
  pthread_mutex_lock(&lock);
  ready++;
  pthread_cond_broadcast(&cond);
  while (!go) pthread_cond_wait(&cond, &lock);
  pthread_mutex_unlock(&lock);
}

// Each level keeps values in locals and on the shadow stack (the array),
// waits at the bottom, and combines them on the way back up.
static uint64_t walk(int id, int depth, uint64_t acc) {
  volatile uint32_t frame[8];  // forces a shadow-stack frame
  for (int i = 0; i < 8; i++) frame[i] = (uint32_t)(acc * 31 + i + depth);
  tls_counter += depth;
  uint64_t here = acc * 6364136223846793005ull + (uint64_t)depth * 1442695040888963407ull + id;
  uint64_t below = depth == 0 ? (wait_for_go(), here) : walk(id, depth - 1, here);
  uint64_t sum = 0;
  for (int i = 0; i < 8; i++) sum += frame[i];
  return below ^ (sum + heap_table[depth % 1024] + here);
}

static void* worker(void* arg) {
  int id = (int)(intptr_t)arg;
  results[id] = walk(id, 300 + id * 50, (uint64_t)id + 1) + tls_counter;
  return NULL;
}

int main(int argc, char** argv) {
  int snapshot = argc > 1 && strcmp(argv[1], "snapshot") == 0;
  heap_table = malloc(1024 * sizeof *heap_table);
  for (int i = 0; i < 1024; i++) heap_table[i] = (uint32_t)i * 2654435761u;
  pthread_t t[WORKERS];
  for (int i = 0; i < WORKERS; i++) pthread_create(&t[i], NULL, worker, (void*)(intptr_t)i);
  pthread_mutex_lock(&lock);
  while (ready < WORKERS) pthread_cond_wait(&cond, &lock);
  pthread_mutex_unlock(&lock);
  if (snapshot) {
    int restored = snap_take();
    printf("snap_take returned %d (generation %d)\n", restored, snap_generation());
  }
  pthread_mutex_lock(&lock);
  go = 1;
  pthread_cond_broadcast(&cond);
  pthread_mutex_unlock(&lock);
  uint64_t check = 0;
  for (int i = 0; i < WORKERS; i++) {
    pthread_join(t[i], NULL);
    printf("worker %d: %016llx\n", i, (unsigned long long)results[i]);
    check ^= results[i];
  }
  printf("checksum %016llx\n", (unsigned long long)check);
  return 0;
}
