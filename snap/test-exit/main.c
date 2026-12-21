// snap/test-exit: exit() from a thread while another writes to stdout. The exit runs on the main
// runtime thread, which flushes stdout: the writer holds stdout's lock while its write waits for the
// main thread. Emscripten runs the exit inside the main thread's processing of proxied calls, where
// the writer's write cannot run: a deadlock. snap.js runs it in a task of its own.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void* writer(void* arg) {
  (void)arg;
  for (unsigned long i = 0;; i++) printf("line %lu of a long enough output to keep the lock busy\n", i);
  return NULL;
}

int main(void) {
  pthread_t t;
  pthread_create(&t, NULL, writer, NULL);
  usleep(200 * 1000);
  fprintf(stderr, "exiting\n");
  exit(7);
}
