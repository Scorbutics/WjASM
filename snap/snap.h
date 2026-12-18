// Whole-process snapshots of an Emscripten pthreads program.
//
// Every thread's wasm call stack is captured with Asyncify: when a snapshot
// is requested, each thread is woken from its futex wait (every blocking
// primitive ends in emscripten_futex_wait) and unwinds itself into a buffer
// in linear memory. Once all have, linear memory alone is the snapshot: the
// registry below, the buffers, the threads' shadow stacks and TLS are all in
// it. A restored instance starts a worker per parked thread, for the same
// pthread_t, and rewinds it back into the wait, which returns as a spurious
// wake-up.
#pragma once
#include <pthread.h>
#include <stdint.h>

enum { SNAP_FREE, SNAP_RUNNING, SNAP_PARKING, SNAP_PARKED };

typedef struct { void* cur; void* end; } snap_async_data;

typedef struct {
  _Atomic int state;
  int taker;                 // the thread that asked for the snapshot
  pthread_t thread;
  void* start;               // entry point and argument, to rewind into
  void* arg;
  void* tls;                 // __tls_base when it parked
  uintptr_t sp;              // __stack_pointer when it parked
  volatile void* wait_addr;  // futex it waits on, to wake it
  snap_async_data* data;     // Asyncify buffer
} snap_thread;

#define SNAP_MAX_THREADS 64

typedef struct {
  uint32_t magic;
  _Atomic int requested;
  _Atomic int parked;
  int generation;            // how many times this memory was restored
  snap_thread t[SNAP_MAX_THREADS];
} snap_registry;

// Takes a snapshot of the whole process. Returns 0 in the process that took
// it (which the host may end) and 1 in a process restored from it.
int snap_take(void);
// Times this memory has been restored.
int snap_generation(void);
