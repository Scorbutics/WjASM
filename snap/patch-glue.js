// Post-link fixes to the JS glue Emscripten generates (java.js), applied by package.sh:
//   node snap/patch-glue.js <java.js>
// Each patch names the generated text it replaces; that text must be there exactly once, or the patch was
// applied already (its replacement is there): anything else fails, so an Emscripten upgrade that changes
// the text is seen here, not as a slower page.
"use strict";
const fs = require("fs");

const patches = [
  {
    // The pthread pool, made when the program starts: its size is a link setting (8). A restored snapshot
    // resumes all of its threads at once, and every thread the pool lacks started then: its worker loads
    // the script and instantiates the program and its libraries on the way to the first answer (~750 ms).
    // A page that knows how many it will need says so (Module.pthreadPoolSize; snap-web.js: the snapshot's).
    name: "pool size from the page",
    from: /var pthreadPoolSize=(\d+);/,
    to: (m) => `var pthreadPoolSize=Module["pthreadPoolSize"]??${m[1]};`,
    done: /var pthreadPoolSize=Module\["pthreadPoolSize"\]\?\?\d+;/,
  },
  {
    // A side module already compiled (sharedModules), loaded asynchronously, was instantiated SYNCHRONOUSLY,
    // which a page's main thread may not do over 8 MB: the main thread had to compile it again from its bytes
    // instead (snap.js, snapDlsyncAsync; ~0.5 s of a restore). Asynchronously, as asked. Only a link with
    // MAIN_MODULE has the loader: a plain one has nothing to fix.
    when: /\bloadWebAssemblyModule\b/,
    name: "a compiled side module instantiated asynchronously",
    from: "if(binary instanceof WebAssembly.Module){var instance=new WebAssembly.Instance(binary,info);return Promise.resolve(postInstantiation(binary,instance))}",
    to: "if(binary instanceof WebAssembly.Module){return WebAssembly.instantiate(binary,info).then(instance=>postInstantiation(binary,instance))}",
  },
  {
    // snap.js's snapDlsyncAsync as linked before the patch above (it dropped the compiled modules so the
    // main thread compiled its own): keeps them. Optional: a java.js linked since has it from snap.js.
    name: "snapDlsyncAsync keeps the compiled modules (glue linked before the change)",
    from: "snapDlsyncAsync=()=>{for(var name in sharedModules)delete sharedModules[name];",
    to: "snapDlsyncAsync=()=>{",
    optional: true,
  },
  // snap.js's and jit_install.js's JIT groups compiled by the page (glue linked before the change): the
  // snapshot's merged groups compiled with the libraries, used once by each thread, recorded when taken.
  {
    name: "snapPrecompileDsos compiles the snapshot's JIT groups too, in parallel (glue linked before)",
    from: 'var snapPrecompileDsos=async(exports,memory)=>{var u8=new Uint8Array(memory.buffer),u32=new Uint32Array(memory.buffer);var at=exports["snap_dsos_addr"]()>>>2,n=u32[at],t=performance.now();for(var i=0;i<n;i++){var dso=u32[at+1+i],data=u32[dso+28>>>2],size=u32[dso+32>>>2];var end=dso+36;while(u8[end])end++;var name=(new TextDecoder).decode(u8.slice(dso+36,end));if(data&&size&&!sharedModules[name])sharedModules[name]=await WebAssembly.compile(u8.slice(data,data+size))}return{count:n,ms:Math.round(performance.now()-t)}};',
    to: 'var snapPrecompileDsos=async(exports,memory,jitGroups=[])=>{var u8=new Uint8Array(memory.buffer),u32=new Uint32Array(memory.buffer);var at=exports["snap_dsos_addr"]()>>>2,n=u32[at],t=performance.now(),work=[];for(var i=0;i<n;i++){var dso=u32[at+1+i],data=u32[dso+28>>>2],size=u32[dso+32>>>2];var end=dso+36;while(u8[end])end++;var name=(new TextDecoder).decode(u8.slice(dso+36,end));if(data&&size&&!sharedModules[name])work.push(((name,bytes)=>WebAssembly.compile(bytes).then(m=>{sharedModules[name]=m}))(name,u8.slice(data,data+size)))}for(var [ptr,len] of jitGroups){ptr>>>=0;if(!(ptr&&len>0&&ptr+len<=u8.length))continue;work.push(((key,bytes)=>WebAssembly.compile(bytes).then(m=>{sharedModules[key]=m},()=>{}))(`jit:${ptr}:${len}`,u8.slice(ptr,ptr+len)))}await Promise.all(work);return{count:n,jit:jitGroups.length,ms:Math.round(performance.now()-t)}};',
    optional: true,
  },
  {
    name: "jitInstance takes a group the page compiled (glue linked before)",
    from: "ptr>>>=0;const bytes=(growMemViews(),HEAPU8).slice(ptr,ptr+len);const module=new WebAssembly.Module(bytes);const imports={};",
    to: 'ptr>>>=0;const key=`jit:${ptr}:${len}`;let module=typeof sharedModules=="object"?sharedModules[key]:undefined;if(module)delete sharedModules[key];else module=new WebAssembly.Module((growMemViews(),HEAPU8).slice(ptr,ptr+len));const imports={};',
    optional: true,
  },
  {
    name: "a merged group recorded while a snapshot is taken (glue linked before)",
    from: "jitInstance(ptr,len);JitInstance.seen+=count}",
    to: 'jitInstance(ptr,len);JitInstance.seen+=count;if(ENVIRONMENT_IS_PTHREAD&&typeof process=="object"&&process.env.SNAP_JIT_GROUPS)postMessage({cmd:CMD_CALL_HANDLER,handler:"snapJitGroup",args:[ptr>>>0,len]})}',
    optional: true,
  },
  {
    // Emscripten 7 instantiates a side module in a function apart from loadWebAssemblyModule: looked for in that one
    // alone, the first patch was never found, and the page threw away every module it had compiled.
    name: "the patched loader is found where Emscripten 7 has it (glue linked before)",
    when: /var instantiateModule=/,
    from: ".test(String(loadWebAssemblyModule)))for(var name in sharedModules)",
    to: ".test(String(loadWebAssemblyModule)+instantiateModule))for(var name in sharedModules)",
    optional: true,
  },
  // A thread started in a worker that had run another one counts its modules from none, and took them all again into a
  // table that has them. Since, jit_catch_up_slow counts what the worker has; an engine linked before asks here.
  {
    name: "a group is not instantiated again in a worker that has it (engine linked before)",
    from: "_jit_instantiate_merged=(ptr,len,count,top)=>{if(wasmTable.length<top)",
    to: "_jit_instantiate_merged=(ptr,len,count,top)=>{if(wasmTable.length>=top&&wasmTable.get(top-1)!==null)return;if(wasmTable.length<top)",
    optional: true,
  },
  {
    name: "a module is not instantiated again in a worker that has it (engine linked before)",
    from: "_jit_instantiate=(ptr,len,index)=>{const funcs=",
    to: "_jit_instantiate=(ptr,len,index)=>{if(index>=0&&index<wasmTable.length&&wasmTable.get(index)!==null)return 1;const funcs=",
    optional: true,
  },
  {
    // snap.js's snapSymbol, a library's functions for the page. (A java.js linked since exports it itself.)
    name: "snapSymbol (glue linked before)",
    from: 'Module["snapDlsyncAsync"]=snapDlsyncAsync;',
    to: 'Module["snapSymbol"]??=name=>{for(var e of [wasmExports,...Object.values(LDSO.loadedLibsByName).map(dso=>dso.exports)])if(e&&typeof e[name]=="function")return e[name];return null};Module["snapDlsyncAsync"]=(snapDlsyncAsync);',
    optional: true,
  },
];

const file = process.argv[2];
if (!file) { console.error("usage: node snap/patch-glue.js <java.js>"); process.exit(2); }
let text = fs.readFileSync(file, "utf8");
const count = (re) => (text.match(new RegExp(re.source ?? re.replace(/[.*+?^${}()|[\]\\]/g, "\\$&"), "g")) || []).length;
for (const p of patches) {
  if (p.when && !p.when.test(text)) continue;
  const n = count(p.from);
  if (n === 1) {
    text = typeof p.from === "string" ? text.replace(p.from, () => p.to) : text.replace(p.from, (...m) => p.to(m));
    console.log(`patch-glue: ${p.name}`);
  } else if (n === 0 && (p.optional || count(p.done ?? p.to) === 1)) {
    // Already applied, or (optional) not needed.
  } else {
    console.error(`patch-glue: "${p.name}": the generated text is there ${n} times, not once (Emscripten changed?)`);
    process.exit(1);
  }
}
fs.writeFileSync(file + ".tmp", text);
fs.renameSync(file + ".tmp", file);
