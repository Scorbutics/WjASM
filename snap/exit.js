// exit() from a thread (the JVM's halt runs on one) is proxied to the main runtime thread, which then
// runs the program's exit: functions registered with atexit, C++ static destructors, a flush of every
// stdio stream. Emscripten runs it inside the main thread's processing of proxied calls, where no
// other proxied call can run: a thread holding stdout's lock while its write waits for the main thread
// never gets it, and the exit spins on that lock forever (found in Chrome by the sowasm session; it
// needs output at the moment of exit). Here the exit runs in a task of its own, where the main thread
// runs proxied calls while it waits for a lock (snap/test-exit).
addToLibrary({
  $exitOnMainThread__deps: ['exit', '$callUserCallback',
#if PROXY_TO_PTHREAD
    '$runtimeKeepalivePop',
#endif
  ],
  $exitOnMainThread__proxy: 'async',
  $exitOnMainThread: (returnCode) => {
    setTimeout(() => callUserCallback(() => {
#if PROXY_TO_PTHREAD
      runtimeKeepalivePop();
#endif
      _exit(returnCode);
    }), 0);
  },
});
