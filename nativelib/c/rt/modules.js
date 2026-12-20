// A translated library as a WebAssembly module of its own, put into the running program (rt/modules.inc). Link: --js-library.
// Under pthreads the memory is shared and the function tables are not: each thread makes its own instance of a module, with
// the module's functions at the same indices.
addToLibrary({
  $ecvModules: new Map(),  // table base -> this JS context's instance (a worker outlives its thread: the next one finds it here)
  // Instantiates on the calling thread. first: the memory at `mem` (zeroed) is also set up, once for all threads.
  // The program's own function, without the JavaScript one that Asyncify puts before each export.
  $ecvExport: (name) => {
    const f = wasmExports[name];
    if (typeof Asyncify != 'undefined' && Asyncify.funcWrappers && typeof f == 'function') {
      if (!ecvExport.raw) { ecvExport.raw = new Map(); for (const [own, wrapper] of Asyncify.funcWrappers) ecvExport.raw.set(wrapper, own); }
      return ecvExport.raw.get(f) || f;
    }
    return f;
  },
  ecv_module_attach__deps: ['$ecvModules', '$ecvExport', '$wasmTable', '$wasmMemory'],
  // parent_table, parent_mem: a cold module's main module (tools/pieces.cpp), whose variables it imports (GOT.mem).
  ecv_module_attach: (bytes, size, mem, table, slots, first, parent_table, parent_mem) => {
    if (ecvModules.has(table)) return;
    const module = new WebAssembly.Module(HEAPU8.slice(bytes, bytes + size));  // (a copy: not from shared memory)
    if (wasmTable.length < table + slots) wasmTable.grow(table + slots - wasmTable.length);
    for (let i = table; i < table + slots; i++) if (wasmTable.get(i)) abort(`ecv: the function table is in use at ${i}`);
    const base = (v) => new WebAssembly.Global({ value: 'i32', mutable: false }, v);
    const env = { memory: wasmMemory, __indirect_function_table: wasmTable, __memory_base: base(mem), __table_base: base(table) };
    const missing = [];
    const got = {}, parent = parent_mem ? ecvModules.get(parent_table) : null;
    for (const i of WebAssembly.Module.imports(module)) {
      if (i.module == 'GOT.mem' && parent) {
        const g = parent.exports[i.name];
        if (g instanceof WebAssembly.Global) { got[i.name] = new WebAssembly.Global({ value: 'i32', mutable: true }, parent_mem + g.value); continue; }
      }
      if (i.module == 'env' && env[i.name]) continue;
      if (i.module == 'env' && wasmExports[i.name]) env[i.name] = ecvExport(i.name);
      else missing.push(`${i.module}.${i.name}`);
    }
    if (missing.length) abort(`ecv: a module needs ${missing.join(', ')}: not exported by the program`);
    const instance = new WebAssembly.Instance(module, { env, 'GOT.mem': got });  // its start function copies the data, the first time only
    if (first && instance.exports.__wasm_apply_data_relocs) instance.exports.__wasm_apply_data_relocs();
    ecvModules.set(table, instance);
  },
  // The address of an exported variable; 0: none.
  ecv_module_symbol__deps: ['$ecvModules'],
  ecv_module_symbol: (table, mem, name) => {
    const g = ecvModules.get(table).exports[UTF8ToString(name)];
    return g instanceof WebAssembly.Global ? mem + g.value : 0;
  },
  // What comes before _ecv_fun_vmas in its exports. 1: found.
  ecv_module_prefix__deps: ['$ecvModules'],
  ecv_module_prefix: (table, to, size) => {
    const end = '_ecv_fun_vmas', name = Object.keys(ecvModules.get(table).exports).find((n) => n.endsWith(end));
    if (name) stringToUTF8(name.slice(0, -end.length), to, size);
    return name ? 1 : 0;
  },
  ecv_modules_here__deps: ['$ecvModules'],
  ecv_modules_here: () => ecvModules.size,
  ecv_module_table_end__deps: ['$wasmTable'],
  ecv_module_table_end: () => wasmTable.length,
});
