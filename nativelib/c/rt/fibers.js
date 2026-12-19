// The stack switches of rt/fibers.inc, with JSPI: a call through WebAssembly.promising runs on a stack of its own, which
// a WebAssembly.Suspending import sets aside until its promise resolves. All on the same thread. Link: --js-library.
addToLibrary({
  $ecvFibers: {},  // parked stack -> what lets it go on
  ecv_fiber_ok: () => typeof WebAssembly.Suspending == 'function' && typeof WebAssembly.promising == 'function',
  // Once the running stack is parked or has returned: calls f(arg) on a new stack.
  ecv_fiber_start__deps: ['$wasmTable'],
  ecv_fiber_start: (f, arg) => {
    Promise.resolve().then(() => WebAssembly.promising(wasmTable.get(f))(arg)).catch((e) => {
      if (e !== 'unwind' && e?.name !== 'ExitStatus') setTimeout(() => { throw e; });  // (those two: the thread's end)
    });
  },
  ecv_fiber_wait__deps: ['$ecvFibers'],
  ecv_fiber_wait: "=typeof WebAssembly.Suspending == 'function' ? new WebAssembly.Suspending((id) => new Promise((go) => { ecvFibers[id] = go; })) : () => abort('no JSPI')",
  ecv_fiber_wake__deps: ['$ecvFibers'],
  ecv_fiber_wake: (id) => { var go = ecvFibers[id]; delete ecvFibers[id]; go(); },
  ecv_fiber_drop__deps: ['$ecvFibers'],
  ecv_fiber_drop: (id) => { delete ecvFibers[id]; },
});
