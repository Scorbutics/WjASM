// Putting JIT'd code into the running program (docs/jit.md, milestones 2 and 3). An Emscripten JS library:
// each function runs on the CALLING thread, against that thread's own instance. Under pthreads every
// thread has its own function table (memory is shared, tables are not), so a module is instantiated, and
// its functions put in the table, once per thread, at the same indices.
addToLibrary({
  // Compiles `len` bytes at `ptr` (a module whose exports are the functions, in order) on this thread,
  // puts its functions at `index`, `index + 1`, ... of this thread's table (grown as needed), and
  // answers how many it put. Index -1: at the end of the table (the first install: its index is then
  // read with jit_table_size before).
  // How many modules this JS instance has instantiated: after a snapshot's restore, none, whatever the
  // thread's count in memory says (jit_restore_thread).
  $JitInstance: { seen: 0 },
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
  $jitInstance__deps: ['$JitInstance', '$wasmTable', '$wasmMemory', '$jitRawExport'],
  $jitInstance: (ptr, len) => {
    // A pointer reaches JS as a signed int: above 2 GB (MAXIMUM_MEMORY=4GB) it is negative, and slice()
    // would count it from the end. Unsigned, as every pointer this file and snap.js read.
    ptr >>>= 0;
    // Compiled already by the page that restored a snapshot (snap.js snapPrecompileDsos: the snapshot's
    // merged groups, from the same bytes at the same place). Used once, then let go: whatever is made at
    // that place later is compiled from its own bytes.
    const key = `jit:${ptr}:${len}`;
    let module = typeof sharedModules == 'object' ? sharedModules[key] : undefined;
    if (module) delete sharedModules[key];
    // A copy: compiling from shared memory is not allowed.
    else module = new WebAssembly.Module(HEAPU8.slice(ptr, ptr + len));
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
  // A merged module of `count` functions, the highest going to `top - 1` of this thread's table.
  jit_instantiate_merged__deps: ['$wasmTable', '$JitInstance', '$jitInstance', '$CMD_CALL_HANDLER'],
  jit_instantiate_merged: (ptr, len, count, top) => {
    if (wasmTable.length < top) wasmTable.grow(top - wasmTable.length);
    jitInstance(ptr, len);
    JitInstance.seen += count;
    // Taking a snapshot (jvm-node.js, SNAP_JIT_GROUPS): the group goes in its header, for the page to compile.
    if (ENVIRONMENT_IS_PTHREAD && typeof process == 'object' && process.env.SNAP_JIT_GROUPS) postMessage({ cmd: CMD_CALL_HANDLER, handler: 'snapJitGroup', args: [ptr >>> 0, len] });
  },
  jit_instantiate__deps: ['$wasmTable', '$JitInstance', '$jitInstance'],
  jit_instantiate: (ptr, len, index) => {
    const funcs = Object.values(jitInstance(ptr, len).exports);
    const at = index < 0 ? wasmTable.length : index;
    if (wasmTable.length < at + funcs.length) wasmTable.grow(at + funcs.length - wasmTable.length);
    funcs.forEach((f, i) => wasmTable.set(at + i, f));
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
