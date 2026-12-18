// Like the JVM launcher: main joins a thread, and that thread takes the
// snapshot while main waits in pthread_join.
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "snap.h"

static void* java_main(void* arg) {
  int restored = arg ? snap_take() : 0;
  printf("java_main: restored=%d generation=%d\n", restored, snap_generation());
  return (void*)(intptr_t)42;
}

int main(int argc, char** argv) {
  pthread_t t;
  pthread_create(&t, NULL, java_main, (void*)(intptr_t)(argc > 1));
  void* r;
  pthread_join(t, &r);
  printf("main: joined, result %d\n", (int)(intptr_t)r);
  return 0;
}
