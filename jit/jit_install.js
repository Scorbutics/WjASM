// Putting JIT'd code into the running program (docs/jit.md, milestones 2 and 3). An Emscripten JS library:
// each function runs on the CALLING thread, against that thread's own instance. Under pthreads every
// thread has its own function table (memory is shared, tables are not), so a module is instantiated, and
// its functions put in the table, once per thread, at the same indices.
addToLibrary({
  // Compiles `len` bytes at `ptr` (a module whose exports are the functions, in order) on this thread,
  // puts its functions at `index`, `index + 1`, ... of this thread's table (grown as needed), and
  // answers how many it put (0: jitRefused). Index -1: at the end of the table (the first install: its index is then
  // read with jit_table_size before).
  // How many modules this JS instance has instantiated: after a snapshot's restore, none, whatever the
  // thread's count in memory says (jit_restore_thread).
  $JitInstance: { seen: 0, compiled: 0 },
  jit_instance_seen__deps: ['$JitInstance'],
  jit_instance_seen: () => JitInstance.seen,
  $jitRawExport__deps: ['$JitInstance'],
  $jitRawExport: (f) => {
    if (!JitInstance.raw) {
      JitInstance.raw = new Map();
      if (typeof Asyncify != 'undefined') for (const [original, wrapper] of Asyncify.funcWrappers) JitInstance.raw.set(wrapper, original);
    }
    return JitInstance.raw.get(f) || f;
  },
  // The machine code compiled code may take in this browser, in MB, all threads together; 0: no limit. Firefox
  // keeps at most 2044 MB of it in a process (js/src/jit/ProcessExecutableMemory.h), java.wasm's and the page's
  // own included, and past that every compilation fails.
  jit_code_browser_limit: () => typeof navigator == 'object' && /\bFirefox\//.test(navigator.userAgent || '') ? 1200 : 0,
  // A module compiled on this thread, counted in the program's memory (jit_code_addr) as Firefox keeps it: twice (its
  // two compilers), each in pages of 64 KB, some 2.2 bytes for one of wasm (measured on an Android app's groups).
  $jitCompile__deps: ['$JitInstance'],
  $jitCompile: (ptr, len) => {
    // WJASM_JIT_REFUSE=n in Node's environment: the engine refuses each thread's modules after n, for the tests.
    if (typeof process == 'object' && process.env && process.env.WJASM_JIT_REFUSE && JitInstance.compiled >= +process.env.WJASM_JIT_REFUSE) throw new RangeError('out of memory (WJASM_JIT_REFUSE)');
    // WJASM_JIT_REFUSE_OTHERS=n: only those of the threads after the first that compiles, which lack what it compiles later.
    if (typeof process == 'object' && process.env && process.env.WJASM_JIT_REFUSE_OTHERS) {
      JitInstance.first ??= Atomics.load(HEAP32, wasmExports['jit_code_addr']() >>> 2) == 0;
      if (!JitInstance.first && JitInstance.compiled >= +process.env.WJASM_JIT_REFUSE_OTHERS) throw new RangeError('out of memory (WJASM_JIT_REFUSE_OTHERS)');
    }
    // A copy: compiling from shared memory is not allowed.
    const module = new WebAssembly.Module(HEAPU8.slice(ptr, ptr + len));
    JitInstance.compiled++;
    Atomics.add(HEAP32, wasmExports['jit_code_addr']() >>> 2, 2 * 64 * Math.ceil(len * 2.2 / 65536));
    return module;
  },
  // Whether the engine had no room for the code: anything else is an error.
  $jitRefused: (e) => {
    if (!/out of memory/i.test(String(e && e.message || e))) throw e;
    err(`[jit] no room for more compiled code in this browser: ${e}`);
    return 0;
  },
  $jitInstance__deps: ['$JitInstance', '$wasmTable', '$wasmMemory', '$jitRawExport', '$jitCompile'],
  // kept: the bytes stay at that address for good (a group).
  $jitInstance: (ptr, len, kept) => {
    // A pointer reaches JS as a signed int: above 2 GB (MAXIMUM_MEMORY=4GB) it is negative, and slice()
    // would count it from the end. Unsigned, as every pointer this file and snap.js read.
    ptr >>>= 0;
    // Compiled already by the page that restored a snapshot (snap.js snapPrecompileDsos: the snapshot's
    // merged groups, from the same bytes at the same place). Used once, then let go: whatever is made at
    // that place later is compiled from its own bytes.
    const key = `jit:${ptr}:${len}`;
    let module = kept && typeof sharedModules == 'object' ? sharedModules[key] : undefined;
    if (module) delete sharedModules[key];
    else module = jitCompile(ptr, len);
    // Every module imports the same (wjit_merge_modules relies on it), but a merged one the table too: the
    // imports are looked up for the first and kept, a third of what a module takes here.
    let imports = JitInstance.imports;
    if (!imports) {
      imports = JitInstance.imports = { env: { table: wasmTable } };  // a merged module puts its functions there itself
      for (const imp of WebAssembly.Module.imports(module)) {
        // The program's memory (shared), for code that reads the interpreter's frames.
        if (imp.kind === 'memory') { (imports[imp.module] ??= {})[imp.name] = wasmMemory; continue; }
        if (imp.kind === 'table') continue;
        // Functions name this program's exports: the runtime helpers the compiled code calls.
        // Asyncify wraps every export in a JS function (its snapshot bookkeeping); compiled code calls the
        // export itself, as java.wasm's own code does. Through the wrapper, a call cost 40x more Java time
        // on a phone's Chrome. An unwind still stops at the outer export's wrapper, which is on the stack.
        const f = jitRawExport(wasmExports[imp.name]);
        if (imp.kind !== 'function' || typeof f !== 'function') throw new Error(`jit: no export ${imp.name} for ${imp.module}.${imp.name}`);
        (imports[imp.module] ??= {})[imp.name] = f;
      }
    }
    return new WebAssembly.Instance(module, imports);
  },
  // A merged module of `count` functions, the highest going to `top - 1` of this thread's table. kept: a group,
  // whose bytes stay; else they are freed after this. 0: the engine has no room for its code (jitRefused).
  jit_instantiate_merged__deps: ['$wasmTable', '$JitInstance', '$jitInstance', '$jitRefused', '$CMD_CALL_HANDLER'],
  jit_instantiate_merged: (ptr, len, count, top, kept) => {
    try {
      if (wasmTable.length < top) wasmTable.grow(top - wasmTable.length);
      jitInstance(ptr, len, kept);
    } catch (e) { return jitRefused(e); }
    JitInstance.seen += count;
    // Taking a snapshot (jvm-node.js, SNAP_JIT_GROUPS): the group goes in its header, for the page to compile.
    if (kept && ENVIRONMENT_IS_PTHREAD && typeof process == 'object' && process.env.SNAP_JIT_GROUPS) postMessage({ cmd: CMD_CALL_HANDLER, handler: 'snapJitGroup', args: [ptr >>> 0, len] });
    return 1;
  },
  jit_instantiate__deps: ['$wasmTable', '$JitInstance', '$jitInstance', '$jitRefused'],
  jit_instantiate: (ptr, len, index) => {
    let funcs;
    try {
      funcs = Object.values(jitInstance(ptr, len, false).exports);
      const at = index < 0 ? wasmTable.length : index;
      if (wasmTable.length < at + funcs.length) wasmTable.grow(at + funcs.length - wasmTable.length);
      funcs.forEach((f, i) => wasmTable.set(at + i, f));
    } catch (e) { return jitRefused(e); }
    JitInstance.seen++;
    return funcs.length;
  },
  jit_table_size__deps: ['$wasmTable'],
  jit_table_size: () => wasmTable.length,
  // WJASM_WEAK_MEMORY=1 in Node's environment: this machine is said to be weakly ordered, for the tests
  // (jit_order.inline.hpp). `was`: what memory says now.
  jit_weak_forced: (was) => {
    if (typeof process != 'object' || !process.env || !process.env.WJASM_WEAK_MEMORY) return 0;
    process._rawDebug(`[jit] a thread asks its memory order: was ${was}, forced to 1`);
    return 1;
  },
  // Whether this thread's table holds a function at `index` (the tests show tables are per thread).
  jit_table_has__deps: ['$wasmTable'],
  jit_table_has: (index) => index < wasmTable.length && wasmTable.get(index) !== null,
});
