// snap/test-dylink: loading a library as a separate module: dlopen() a SIDE_MODULE, call into it from
// threads that wait inside it (in the library's frames), snapshot them there, continue after a restore.
//   main            run straight through
//   main snapshot   take a snapshot once the workers wait
#include <dlfcn.h>
#include <emscripten.h>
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
static uint64_t results[WORKERS];
typedef uint64_t (*walk_fn)(int, int, uint64_t);
static walk_fn walk;

void main_wait(int id) {
  pthread_mutex_lock(&lock);
  ready++;
  pthread_cond_broadcast(&cond);
  while (!go) pthread_cond_wait(&cond, &lock);
  pthread_mutex_unlock(&lock);
}
uint32_t main_value(uint32_t v) { return v * 2654435761u + 12345; }

static void* worker(void* arg) {
  int id = (int)(intptr_t)arg;
  results[id] = walk(id, 200 + id * 40, (uint64_t)id + 1);
  return NULL;
}

int main(int argc, char** argv) {
  int snapshot = argc > 1 && strcmp(argv[1], "snapshot") == 0;
  void* lib = dlopen("/libside.so", RTLD_NOW);
  if (!lib) { printf("dlopen: %s\n", dlerror()); return 1; }
  walk = (walk_fn)dlsym(lib, "side_walk");
  if (!walk) { printf("dlsym: %s\n", dlerror()); return 1; }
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
