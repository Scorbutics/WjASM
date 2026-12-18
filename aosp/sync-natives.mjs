// Which functions in the table can NEVER suspend: the natives the bridge may call synchronously.
//
//   node sync-natives.mjs <motu_native.wasm> <out.json> [wasm-dis] [symbol map]
//
// A native entered through WebAssembly.promising costs a JSPI round trip even when it never calls back
// into Java (measured: ~0.5 ms a call, 40% of a request). Calling the raw table function instead is a
// plain wasm call, but it TRAPS if anything below it reaches a suspending import (`__asyncjs__*`, the
// bridge's upcalls), so the answer has to be proved, not guessed. This reads the module's call graph:
//   - a direct call is an edge to that function or import;
//   - a call_indirect may reach ANY table function with the same signature (sound, coarse: a native
//     that calls through JNIEnv's function table is "may suspend", as it should be);
// and propagates "may suspend" backwards from the suspending imports. Out: the table indices (the
// function pointers RegisterNatives receives) of every function that cannot reach one.
//
// One refinement, itself proved from the module: `operator new` calls the installed new-handler
// through a `void()` pointer, which the signature rule would let reach any `void()` in the table,
// making everything that allocates "may suspend". When nothing in the module can install a handler
// (no `set_new_handler`), that call never runs and is ignored. It needs names: the link's symbol map
// (`--emit-symbol-map`), or a module that keeps its names.

import { execFileSync } from 'node:child_process';
import { readFileSync, writeFileSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const [wasm, out, dis = 'wasm-dis', symbolMap] = process.argv.slice(2);
if (!wasm || !out) {
  console.error('usage: node sync-natives.mjs <motu_native.wasm> <out.json> [wasm-dis]');
  process.exit(2);
}
const dir = mkdtempSync(join(tmpdir(), 'motu-sync-'));
const watPath = join(dir, 'm.wat');
execFileSync(dis, [wasm, '-o', watPath], { stdio: 'inherit' });
const wat = readFileSync(watPath, 'utf8');
rmSync(dir, { recursive: true, force: true });

const SUSPENDING = /^(__asyncjs__|invoke_)/; // what emscripten wraps in WebAssembly.Suspending (see the glue)

const sigOf = (text) => {
  const params = [...text.matchAll(/\(param((?:\s+(?:\$\S+\s+)?[a-z0-9]+)+)\)/g)]
    .flatMap((m) => m[1].trim().split(/\s+/).filter((t) => !t.startsWith('$')));
  const results = [...text.matchAll(/\(result((?:\s+[a-z0-9]+)+)\)/g)].flatMap((m) => m[1].trim().split(/\s+/));
  return `${params.join(',')}->${results.join(',')}`;
};

const types = new Map();    // type index -> signature
const sig = new Map();      // function name -> signature
const calls = new Map();    // function name -> Set of callee names
const indirect = new Map(); // function name -> Set of signatures it calls indirectly
const imports = new Set();
const suspendingImports = new Set();
let table = [];             // table index -> function name
let tableBase = 0;
let current = null;

// An identifier: `$name`, or `$"quoted name"` when the module keeps C++ names (--profiling-funcs).
const ID = String.raw`\$("(?:[^"\\]|\\.)*"|[^\s()"]+)`;
const reType = new RegExp(String.raw`^ \(type ${ID} \(func(.*)$`);
const reImport = new RegExp(String.raw`^ \(import "[^"]*" "([^"]+)" \(func ${ID}`);
const reFunc = new RegExp(String.raw`^ \(func ${ID}(.*)$`);
const reTypeUse = new RegExp(String.raw`^\s*\(type ${ID}\)`);
const reElem = new RegExp(String.raw`^ \(elem ${ID} \(i32\.const (\d+)\) (?:func )?(.*)\)$`);
const reIds = new RegExp(ID, 'g');
const reCall = new RegExp(String.raw`\((?:return_)?call ${ID}`, 'g');
const reCallIndirect = new RegExp(String.raw`\((?:return_)?call_indirect (?:${ID} )?\(type ${ID}\)`, 'g');

for (const line of wat.split('\n')) {
  if (line.startsWith(' (type ')) {
    const m = line.match(reType);
    if (m) types.set(m[1], sigOf(m[2]));
    continue;
  }
  if (line.startsWith(' (import ')) {
    const m = line.match(reImport);
    if (m) {
      imports.add(m[2]);
      if (SUSPENDING.test(m[1])) suspendingImports.add(m[2]);
    }
    continue;
  }
  if (line.startsWith(' (func ')) {
    const m = line.match(reFunc);
    current = m[1];
    const t = m[2].match(reTypeUse);
    sig.set(current, t ? types.get(t[1]) : sigOf(m[2]));
    calls.set(current, new Set());
    indirect.set(current, new Set());
    continue;
  }
  if (line.startsWith(' (elem ')) {
    const m = line.match(reElem);
    if (!m) throw new Error(`unexpected elem segment: ${line.slice(0, 120)}`);
    tableBase = Number(m[2]);
    table = [...m[3].matchAll(reIds)].map((x) => x[1]);
    current = null;
    continue;
  }
  if (!current || !line.includes('call')) continue;
  for (const m of line.matchAll(reCall)) calls.get(current).add(m[1]);
  for (const m of line.matchAll(reCallIndirect)) {
    const t = types.get(m[2]);
    if (!t) throw new Error(`call_indirect through unknown type $${m[2]}`);
    indirect.get(current).add(t);
  }
  if (/\((?:return_)?call_ref/.test(line)) indirect.get(current).add('*'); // a typed function reference: anything
}
// Names: a module's own (`$"…"`), or the symbol map's, which numbers imports first.
const symbols = new Map();
if (symbolMap) {
  for (const l of readFileSync(symbolMap, 'utf8').split('\n')) {
    const i = l.indexOf(':');
    if (i > 0) symbols.set(Number(l.slice(0, i)), l.slice(i + 1));
  }
}
const nameOf = (f) => (/^\d+$/.test(f) && symbols.size ? symbols.get(Number(f) + imports.size) ?? f : f);

const ignoreIndirect = new Set(); // functions whose indirect calls are proved never to run
const fatal = new Set();          // functions that never return: they end the process
const FATAL = /^(abort|__assert_fail|__android_log_assert|__android_log_call_aborter|__android_log_default_aborter|std::terminate\(\)|std::__terminate.*|__cxa_pure_virtual|__cxa_deleted_virtual)$/;
const named = [...calls.keys()].map((f) => [f, nameOf(f)]);
if (named.some(([f, n]) => n !== f)) {
  if (!named.some(([, n]) => /set_new_handler/.test(n))) {
    for (const [f, n] of named) if (/^"?operator new\b/.test(n)) ignoreIndirect.add(f);
    console.log(`sync-natives: no set_new_handler in the module, so operator new never calls a handler (${ignoreIndirect.size} functions)`);
  }
  // A path that ends the process does not count: if a native called synchronously reaches one, the
  // module traps instead of aborting, and it dies either way. What is lost is only the abort hook's
  // last words (HostRuntime's abort_handler printing the pending Java exception through JNI).
  for (const [f, n] of named) if (FATAL.test(n)) fatal.add(f);
  console.log(`sync-natives: ${fatal.size} process-ending functions do not count (${[...fatal].map(nameOf).join(', ')})`);
} else console.log('sync-natives: no names (pass the symbol map) — operator new and fatal paths count as "may suspend"');

if (!table.length) throw new Error('no elem segment: cannot map function pointers');
if (!suspendingImports.size) throw new Error('no suspending import found: is this a JSPI build?');

// Fixpoint: a function may suspend if it calls one that may, or calls indirectly through a signature
// that some suspending table function has.
const may = new Set(suspendingImports);
const why = new Map(); // function -> what made it "may suspend" (a callee, or an indirect signature)
const sigOwner = new Map(); // signature -> the first table function that made it suspending
const suspendingSigs = new Set();
const tableSet = new Set(table);
let changed = true;
let rounds = 0;
while (changed) {
  changed = false;
  rounds++;
  for (const [f, cs] of calls) {
    if (may.has(f) || fatal.has(f)) continue;
    let hit = null;
    for (const c of cs) if (may.has(c)) { hit = c; break; }
    if (!hit && !ignoreIndirect.has(f)) for (const s of indirect.get(f)) if (s === '*' || suspendingSigs.has(s)) { hit = { sig: s, via: sigOwner.get(s) }; break; }
    if (hit) {
      may.add(f);
      why.set(f, hit);
      if (tableSet.has(f) && !suspendingSigs.has(sig.get(f))) {
        suspendingSigs.add(sig.get(f));
        sigOwner.set(sig.get(f), f);
      }
      changed = true;
    }
  }
}

// MOTU_SYNC_WHY=<regex>: for each matching function, the chain that makes it "may suspend".
if (process.env.MOTU_SYNC_WHY) {
  const re = new RegExp(process.env.MOTU_SYNC_WHY);
  for (const f of calls.keys()) {
    if (!re.test(nameOf(f))) continue;
    if (!may.has(f)) { console.log(`${nameOf(f)}: never suspends`); continue; }
    const chain = [nameOf(f)];
    for (let g = f, i = 0; why.has(g) && i < 40; i++) {
      const w = why.get(g);
      chain.push(typeof w === 'string' ? nameOf(w) : `[call_indirect ${w.sig}, which ${w.via ? nameOf(w.via) : 'any function'} has]`);
      g = typeof w === 'string' ? w : w.via;
      if (!g) break;
    }
    console.log(chain.join('\n   -> '));
  }
}

const sync = [];
table.forEach((f, i) => { if (!may.has(f) && !imports.has(f)) sync.push(tableBase + i); });
writeFileSync(out, JSON.stringify({ wasmBytes: readFileSync(wasm).length, sync }));
console.log(`sync-natives: ${calls.size} functions, ${may.size - suspendingImports.size} may suspend `
  + `(${suspendingImports.size} suspending imports, ${suspendingSigs.size} signatures, ${rounds} rounds); `
  + `${sync.length} of ${table.length} table entries can be called synchronously -> ${out}`);
