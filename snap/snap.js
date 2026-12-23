// JS half of snap.c, linked with --js-library. Overrides Emscripten's
// invokeEntryPoint, which every pthread's worker runs its entry point
// through, so that a thread can unwind out of it (parked) or be rewound
// into it (restored).
//
// snap_thread layout (wasm32), from snap.h:
//   0 state  4 taker  8 thread  12 start  16 arg  20 tls  24 sp
//   28 wait_addr  32 data
// snap_registry: 0 magic  4 requested  8 parked  12 generation  16 t[]
// States: SNAP_RUNNING = 1, SNAP_PARKED = 3 (inlined: library scope is not emitted).

addToLibrary({
  $Snap__deps: ['$wasmTable'],
  $Snap: {
    unwinding: 0,
    rewinding: false,
    breath: false,
    breaths: 0,
    debug: null,  // read at run time: a library object's fields are evaluated at link time
    // The thread's Asyncify state, for JIT-compiled code (jit/bytecode_jit.hpp, SNAPSHOTS): 0, 1 unwinding,
    // 2 rewinding. That code is not instrumented: it checks this word after each call that may park.
    jit(v) { if (wasmExports['jit_async_addr']) HEAP32[wasmExports['jit_async_addr']() >>> 2] = v; },
    log(e, what) {
      var d = HEAPU32[(e + 32) >>> 2];
      err(`snap: ${what} table=${wasmTable.length} thread=${HEAPU32[(e + 8) >>> 2]} start=${HEAPU32[(e + 12) >>> 2]} arg=${HEAPU32[(e + 16) >>> 2]} tls=${HEAPU32[(e + 20) >>> 2]} sp=${HEAPU32[(e + 24) >>> 2]} buf=${HEAPU32[d >>> 2] - d - 8}B`);
    },
  },

  snap_breath__deps: ['$Snap'],
  snap_breath: () => { Snap.breath = true; },

#if MAIN_MODULE
  // dlopen loads synchronously, as without Asyncify. With ASYNCIFY, Emscripten unwinds the caller to load
  // the library asynchronously, and the other threads never get it in their table. Every thread that
  // calls dlopen is a worker (PROXY_TO_PTHREAD), where compiling a module synchronously is allowed.
  _dlopen_js__deps: ['$dlopenInternal', 'snap_dso_note'],
  _dlopen_js__async: false,
  _dlopen_js: (handle) => {
    var ok = dlopenInternal(handle, { loadAsync: false });
    if (ok) _snap_dso_note(handle);
    return ok;
  },

  // A function by its C name, of the program or of a library this thread has loaded, or null. Emscripten
  // puts the program's exports on Module and never a library's: a page that calls into native code asks
  // here, and does not depend on which module that code was linked into.
  $snapSymbol__deps: ['$LDSO'],
  $snapSymbol: (name) => {
    for (var e of [wasmExports, ...Object.values(LDSO.loadedLibsByName).map((dso) => dso.exports)]) {
      if (e && typeof e[name] == 'function') return e[name];
    }
    return null;
  },

  // Before a restored instance starts (snap-web.js, in instantiateWasm): the libraries its program had
  // loaded, compiled from the bytes Emscripten keeps in memory for its threads (struct dso: file_data at
  // 28, its size at 32, the name at 36), into sharedModules, where every load looks first: the main
  // thread then instantiates them without compiling (a page may not compile over 8 MB synchronously
  // there), and the threads get them compiled with the runtime's.
  $snapDlsyncAsync__deps: ['$makePromise', '_emscripten_dlsync_self_async', '$runtimeKeepalivePush', '$runtimeKeepalivePop', '$loadWebAssemblyModule'],
  $snapDlsyncAsync: () => {
    // The compiled modules (snapPrecompileDsos), instantiated asynchronously: Emscripten's loader does that
    // synchronously, which a page's main thread may not do over 8 MB, unless snap/patch-glue.js fixed it
    // (package.sh runs it). Glue it did not fix (another link): this thread compiles its own again from the
    // bytes, as it always did (~0.5 s of a restore); the threads already have theirs.
    var loader = String(loadWebAssemblyModule) + (typeof instantiateModule == 'function' ? instantiateModule : '');  // Emscripten 7 has it in the second
    if (!/WebAssembly\.instantiate\(binary,\s*info\)\.then\(\(?instance\)?\s*=>/.test(loader)) {
      for (var name in sharedModules) delete sharedModules[name];
    }
    // Awaited in onRuntimeInitialized: the runtime would end when that returns, nothing keeping it
    // alive before the threads resume (snapResumeThreads, right after it resolves, keeps it then).
    runtimeKeepalivePush();
    var p = makePromise();
    __emscripten_dlsync_self_async(p.id);
    return p.promise.then((r) => { runtimeKeepalivePop(); return r; });
  },

  // jitGroups: the JIT's merged modules a snapshot holds ([address, length], recorded as they were first
  // instantiated: jit_install.js, jvm-node.js), compiled here too, under "jit:<address>:<length>": the
  // threads get them with the libraries and instantiate them, where each thread compiled every one of
  // them again, synchronously, on its way to its first compiled method. All compiled in parallel.
  $snapPrecompileDsos: async (exports, memory, jitGroups = []) => {
    var u8 = new Uint8Array(memory.buffer), u32 = new Uint32Array(memory.buffer);
    var at = exports['snap_dsos_addr']() >>> 2, n = u32[at], t = performance.now(), work = [];
    for (var i = 0; i < n; i++) {
      var dso = u32[at + 1 + i], data = u32[(dso + 28) >>> 2], size = u32[(dso + 32) >>> 2];
      var end = dso + 36; while (u8[end]) end++;
      var name = new TextDecoder().decode(u8.slice(dso + 36, end));
      if (data && size && !sharedModules[name]) work.push(((name, bytes) => WebAssembly.compile(bytes).then((m) => { sharedModules[name] = m; }))(name, u8.slice(data, data + size)));
    }
    for (var [ptr, len] of jitGroups) {
      ptr >>>= 0;
      if (!(ptr && len > 0 && ptr + len <= u8.length)) continue;
      // A group that does not compile (it never would: it ran) is left to the thread, which reports it.
      work.push(((key, bytes) => WebAssembly.compile(bytes).then((m) => { sharedModules[key] = m; }, () => {}))(`jit:${ptr}:${len}`, u8.slice(ptr, ptr + len)));
    }
    await Promise.all(work);
    return { count: n, jit: jitGroups.length, ms: Math.round(performance.now() - t) };
  },
#endif

  snap_unwind__deps: ['$Snap'],
  snap_unwind: (e) => {
    if (Snap.rewinding) {
      // The rewind reached the call that unwound: it returns from here.
      Snap.rewinding = false;
      wasmExports['asyncify_stop_rewind']();
      Snap.jit(0);
      if (Snap.debug) Snap.log(e, 'rewound');
      return;
    }
    if (Snap.debug ??= typeof process == 'object' && !!process.env.SNAP_DEBUG) {
      // Asyncify cannot unwind through a JS frame: one between this thread's wasm frames (an invoke_*
      // trampoline, libffi's JS call) makes the stack impossible to rewind. List the stack as it parks.
      var old = Error.stackTraceLimit;
      Error.stackTraceLimit = 1000;
      var frames = new Error().stack.split('\n').slice(2).map((l) => l.trim().replace(/^at /, ''));
      Error.stackTraceLimit = old;
      var firstWasm = frames.findIndex((f) => f.includes('wasm://')), lastWasm = frames.findLastIndex((f) => f.includes('wasm://'));
      var js = frames.slice(firstWasm, lastWasm + 1).filter((f) => !f.includes('wasm://'));
      var names = frames.filter((f) => f.includes('wasm://')).map((f) => f.replace(/ \(wasm:.*$/, '').replace(/^java\.wasm\./, ''));
      var squeezed = names.filter((n, i) => !(/main_loop|normal_entry/.test(n) && /main_loop|normal_entry/.test(names[i - 1] || '')));
      Snap.log(e, `parking: ${names.length} wasm frames${js.length ? ', JS FRAMES BETWEEN: ' + js.join(' | ') : ''} :: ${squeezed.slice(0, 40).join(' < ')}`);
    }
    Snap.unwinding = e;
    Snap.jit(1);
    wasmExports['asyncify_start_unwind'](HEAPU32[(e + 32) >>> 2]);
  },

  // Emscripten points a new thread's stack pointer at the top of its stack
  // and runs C there (TLS, mailbox) before the entry point. A restored
  // thread's top of stack holds its outermost live frames, so it starts
  // below them, at the stack pointer it parked with.
  $establishStackSpace__deps: ['emscripten_stack_set_limits', '$stackRestore', 'snap_registry_addr'],
  $establishStackSpace: (pthread_ptr) => {
    var stackHigh = {{{ makeGetValue('pthread_ptr', C_STRUCTS.pthread.stack, '*') }}};
    var stackSize = {{{ makeGetValue('pthread_ptr', C_STRUCTS.pthread.stack_size, '*') }}};
    _emscripten_stack_set_limits(stackHigh, stackHigh - stackSize);
    var sp = stackHigh;
    var reg = _snap_registry_addr();
    for (var i = 0; i < 64; i++) {
      var e = reg + 16 + i * 36;
      if (HEAP32[e >>> 2] === 3 && HEAPU32[(e + 8) >>> 2] === pthread_ptr >>> 0) sp = HEAPU32[(e + 24) >>> 2];
    }
    stackRestore(sp);
  },

  // Debug: which thread's data is freed.
  $cleanupThread__deps: ['$PThread', '$Snap'],
  $cleanupThread: (pthread_ptr) => {
    if (Snap.debug ??= typeof process == 'object' && !!process.env.SNAP_DEBUG) err(`snap: cleanupThread ${pthread_ptr}`);
    PThread.returnWorkerToPool(PThread.pthreads[pthread_ptr]);
  },

  // Rewinds a parked thread on the worker that runs it: the stack is in its
  // Asyncify buffer, its TLS and shadow stack where they were.
  $snapRewind__deps: ['$wasmTable', '$Snap', '$stackRestore', 'snap_set_tls_base'],
  $snapRewind: (e, entry, arg) => {
    if (Snap.debug ??= typeof process == 'object' && !!process.env.SNAP_DEBUG) Snap.log(e, 'resume');
    _snap_set_tls_base(HEAPU32[(e + 20) >>> 2]);
    stackRestore(HEAPU32[(e + 24) >>> 2]);
    Atomics.store(HEAP32, e >>> 2, 1);
    // JIT-compiled code on this stack: in this thread's table before the rewind reaches it.
    if (wasmExports['jit_restore_thread']) wasmExports['jit_restore_thread']();
    Snap.jit(2);
    Snap.rewinding = true;
    wasmExports['asyncify_start_rewind'](HEAPU32[(e + 32) >>> 2]);
    try {
      return entry(arg);
    } catch (x) {
      if (Snap.debug) Snap.log(e, `threw ${x} ${x?.stack?.split('\n').slice(0, 12).join(' | ')}`);
      throw x;
    }
  },

  $invokeEntryPoint__deps: ['_emscripten_thread_exit', '$runtimeKeepalivePop', '$Snap', '$stackRestore', '$snapRewind', '$snapLeft',
    'snap_entry_self', 'snap_register',
#if MAIN_MODULE
    '_emscripten_dlsync_self',
#endif
  ],
  $invokeEntryPoint: (ptr, arg) => {
    runtimeKeepaliveCounter = 0;
    noExitRuntime = 0;
#if MAIN_MODULE
    // Libraries loaded at run time (dlopen) into this thread's table first, as Emscripten's own
    // invokeEntryPoint does: the entry point, or what it calls, may be in one.
    __emscripten_dlsync_self();
#endif
    var entry = getWasmTableEntry(ptr);
    var e = _snap_entry_self();
    var result;
    if (e && Atomics.load(HEAP32, e >>> 2) === 3) {
      // A thread of the snapshot, started again in a restored instance.
      // Debug (SNAP_BARRIER): rewind only once every restored thread is here.
      if (typeof process == 'object' && process.env.SNAP_BARRIER) {
        var reg0 = _snap_registry_addr();
        Atomics.add(HEAP32, (reg0 + 8) >>> 2, 1);
        Atomics.notify(HEAP32, (reg0 + 8) >>> 2);
        var want = Number(process.env.SNAP_BARRIER);
        while (Atomics.load(HEAP32, (reg0 + 8) >>> 2) < want) Atomics.wait(HEAP32, (reg0 + 8) >>> 2, Atomics.load(HEAP32, (reg0 + 8) >>> 2), 100);
      }
      result = snapRewind(e, entry, arg);
    } else {
      e = _snap_register(ptr, arg);
      result = entry(arg);
    }
    snapLeft(e, entry, arg, result);
  },

  // The thread's entry point came back to JavaScript: for a breath, parked for a snapshot, or ended.
  $snapLeft__deps: ['_emscripten_thread_exit', '$runtimeKeepalivePush', '$runtimeKeepalivePop', '$keepRuntimeAlive', '$Snap', '$CMD_CALL_HANDLER', '$snapRewind',
    'snap_unregister', 'snap_live_count', 'snap_registry_addr'],
  $snapLeft: (e, entry, arg, result, again) => {
    var back = () => { runtimeKeepalivePop(); snapLeft(e, entry, arg, snapRewind(e, entry, arg), true); };
    if (Snap.unwinding && Snap.breath) {
      // A breath (snap_set_idle): back in the loop's next task, after those already waiting.
      wasmExports['asyncify_stop_unwind']();
      Snap.unwinding = 0;
      Snap.breath = false;
      Snap.breaths++;
      Snap.jit(0);
      if (!Snap.channel) {
        Snap.channel = new MessageChannel();
        Snap.channel.port1.onmessage = () => Snap.back();
      }
      Snap.back = back;
      runtimeKeepalivePush();
      Snap.channel.port2.postMessage(0);
      return;
    }
    if (Snap.unwinding) {
      // Parked: the wasm stack is in the buffer; this worker stays idle.
      wasmExports['asyncify_stop_unwind']();
      Snap.unwinding = 0;
      Snap.jit(0);
      Atomics.store(HEAP32, e >>> 2, 3);
      if (Snap.debug ??= typeof process == 'object' && !!process.env.SNAP_DEBUG) Snap.log(e, 'parked');
      var reg = _snap_registry_addr();
      Atomics.add(HEAP32, (reg + 8) >>> 2, 1);
      Atomics.notify(HEAP32, (reg + 8) >>> 2);
      if (HEAP32[(e + 4) >>> 2]) {
        // The taker parks last: wait for the others, then hand memory over.
        var live = _snap_live_count();
        for (;;) {
          var n = Atomics.load(HEAP32, (reg + 8) >>> 2);
          if (n >= live) break;
          Atomics.wait(HEAP32, (reg + 8) >>> 2, n, 1000);
        }
        postMessage({ cmd: CMD_CALL_HANDLER, handler: 'onSnapshot', args: [] });
      }
      // Resumed in this same process when the host bumps the generation.
      var gen = Atomics.load(HEAP32, (reg + 12) >>> 2);
      Atomics.waitAsync(HEAP32, (reg + 12) >>> 2, gen).value.then(() => {
        back();
      });
      runtimeKeepalivePush();
      return;
    }
    if (Snap.debug) Snap.log(e, `exit result=${result} rewinding=${Snap.rewinding}`);
    _snap_unregister(e);
    if (!again && keepRuntimeAlive()) {
      EXITSTATUS = result;
      return;
    }
    __emscripten_thread_exit(result);
  },

  // Replaces __wasm_call_ctors in a restored instance: memory already holds
  // every constructed object; only the runtime thread's wasm globals and
  // mailbox need setting, then the snapshot's threads start again.
  $snapRestoreRuntime__deps: ['_emscripten_init_main_thread_js', '_emscripten_thread_mailbox_await',
    'emscripten_main_runtime_thread_id', '$spawnThread', 'snap_registry_addr',
#if MAIN_MODULE
    '_emscripten_dlsync_self',
#endif
  ],
  $snapRestoreRuntime: () => {
    var main = _emscripten_main_runtime_thread_id();
    if (Module.snapDebug) err(`snap: main=${main} self=${HEAPU32[main >>> 2]} mem=${HEAP8.length}`);
    __emscripten_init_main_thread_js(main);
#if MAIN_MODULE
    // The libraries the snapshot's program had loaded (dlopen), at the addresses memory holds for them:
    // this thread too calls into them (functions they registered to run at exit, calls proxied here).
    // A page may not instantiate one over 8 MB synchronously on its main thread: it awaits
    // snapDlsyncAsync before the threads resume (snap-web.js).
    if (!ENVIRONMENT_IS_WEB) __emscripten_dlsync_self();
#endif
    __emscripten_thread_mailbox_await(main);
  },

  // Emscripten's proxyToMainThread, counted: while a thread waits for a call it proxied to the main
  // runtime thread (a system call, a JS library function), its stack holds JS frames that Asyncify
  // cannot unwind, so it must not park there (__wrap_emscripten_futex_wait reads the count).
  $proxyToMainThread__deps: ['_emscripten_run_js_on_main_thread', '$serializeProxiedArgs', '$withStackSave', 'snap_js_depth_addr'],
  $proxyToMainThread: (funcIndex, emAsmAddr, proxyMode, ...callArgs) => withStackSave(() => {
    var [bufPtr, bufSize] = serializeProxiedArgs(callArgs);
    var depth = _snap_js_depth_addr() >>> 2;
    HEAP32[depth]++;
    try {
      return __emscripten_run_js_on_main_thread(funcIndex, emAsmAddr, bufSize, bufPtr, proxyMode);
    } finally {
      HEAP32[depth]--;
    }
  }),

  // A snapshot asked by the host: every thread parks at its next wait (snap_request in snap.c).
  // snapCounts() tells when all have: { live, parked }.
  $snapRequest__deps: ['snap_request'],
  $snapRequest: () => _snap_request(),
  $snapFfiLast__deps: ['snap_ffi_last_addr'],
  $snapFfiLast: () => { const a = _snap_ffi_last_addr() >>> 2; return { fn: HEAP32[a], key: HEAP32[a + 1] }; },
  $snapCounts__deps: ['snap_live_count', 'snap_parked_count'],
  $snapCounts: () => ({ live: _snap_live_count(), parked: _snap_parked_count() }),

  // Resumes the snapshot's threads in the process that took it.
  $snapContinue__deps: ['snap_registry_addr'],
  $snapContinue: () => {
    var reg = _snap_registry_addr();
    HEAP32[(reg + 4) >>> 2] = 0;
    HEAP32[(reg + 8) >>> 2] = 0;
    Atomics.add(HEAP32, (reg + 12) >>> 2, 1);
    Atomics.notify(HEAP32, (reg + 12) >>> 2);
  },

  $snapResumeThreads__deps: ['$spawnThread', 'snap_registry_addr', 'snap_debug_addr', '_emscripten_thread_set_strongref', '$runtimeKeepalivePush'],
  $snapResumeThreads: () => {
    if (typeof process == 'object' && process.env.SNAP_DEBUG) HEAP32[_snap_debug_addr() >>> 2] = 1;
    // As callMain does for PROXY_TO_PTHREAD: the runtime lives until the
    // proxied main calls exit.
    runtimeKeepalivePush();
    var reg = _snap_registry_addr();
    HEAP32[(reg + 4) >>> 2] = 0;            // requested
    HEAP32[(reg + 8) >>> 2] = 0;            // parked
    HEAP32[(reg + 12) >>> 2] += 1;          // generation
    // What the machine that took the snapshot answered is not this one's (jit_order.inline.hpp): fences in every
    // barrier, until a thread has asked. No thread runs yet.
    if (wasmExports['jit_order_addr']) {
      var order = wasmExports['jit_order_addr']() >>> 2;
      if (typeof process == 'object' && process.env.WJASM_WEAK_MEMORY) process._rawDebug(`[jit] restored: weak memory was ${HEAP32[order]}, now 1`);
      HEAP32[order] = 1;
    }
    if (wasmExports['jit_code_restored']) wasmExports['jit_code_restored'](_jit_code_browser_limit());
    var resumed = 0;
    for (var i = 0; i < 64; i++) {
      var e = reg + 16 + i * 36;
      if (HEAP32[e >>> 2] !== 3) continue;
      var rc = spawnThread({ pthread_ptr: HEAPU32[(e + 8) >>> 2], startRoutine: HEAPU32[(e + 12) >>> 2], arg: HEAPU32[(e + 16) >>> 2] });
      if (rc) throw new Error('snap: no worker for a parked thread: ' + rc);
      // The original workers were referenced as their threads required
      // (the proxied main strongly); keep each restored one referenced.
      __emscripten_thread_set_strongref(HEAPU32[(e + 8) >>> 2]);
      resumed++;
    }
    return resumed;
  },
});

