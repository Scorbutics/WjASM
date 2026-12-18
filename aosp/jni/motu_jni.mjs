// motu: the JS half of a JNI for native code compiled to wasm, running under CheerpJ.
//
// motu_jni.c gives the wasm module a JNIEnv whose entries land here (Module.motuJni). This file keeps
// references as integer handles, encodes strings, copies arrays across the wasm memory boundary, and
// does every class-level operation through dev.motu.android.web.MotuJni (reflection on the class loader
// that loaded the library — Robolectric's sandbox — because CheerpJ's own view of Java resolves classes
// through the application loader and shows public members only).
//
// RegisterNatives installs one function per JNI short name in the `natives` object handed to
// cheerpjInit: CheerpJ looks a native up there at its first call, and asks only for the short name, so
// overloads are told apart here, by arity and argument types.
//
// What CheerpJ hands a JS native (measured): long = BigInt (return it as a Number: a BigInt becomes 0),
// primitive arrays = live typed arrays, String = JS string, objects = proxies. A Java exception object
// thrown from a native is thrown in Java; any other thrown value stops the thread, so none escapes here.

const REF = { NEW_LOCAL: 1, NEW_GLOBAL: 2, NEW_WEAK: 3, DELETE: 4, SAME: 5, TYPE: 6, PUSH: 7, POP: 8 };
const STR = { NEW_UTF: 1, NEW_UTF16: 2, LENGTH: 3, UTF_LENGTH: 4, GET_UTF: 5, GET_UTF16: 6, RELEASE: 7, REGION: 8, UTF_REGION: 9 };
const ARR = { LENGTH: 1, NEW: 2, GET_ELEMENTS: 3, RELEASE_ELEMENTS: 4, GET_REGION: 5, SET_REGION: 6, NEW_OBJECT: 7, GET_OBJECT: 8, SET_OBJECT: 9 };
const EXC = { THROW: 1, CHECK: 2, OCCURRED: 3, CLEAR: 4, DESCRIBE: 5 };
const ASYNC = { THROW_NEW: 1, OBJECT_CLASS: 2, IS_INSTANCE: 3, SUPERCLASS: 4, ASSIGNABLE: 5, ALLOC: 6 };
const CALL = { VIRTUAL: 0, NONVIRTUAL: 1, STATIC: 2, NEW: 3 };

const TYPED = {
  Z: Uint8Array, B: Int8Array, C: Uint16Array, S: Int16Array, I: Int32Array, J: BigInt64Array,
  F: Float32Array, D: Float64Array,
};

/** Parses "(IJLjava/lang/String;[F)V" into { params: ['I','J','L','L'], ret: 'V' }. */
export function parseSig(sig) {
  const params = [];
  let i = 1;
  const one = () => {
    let c = sig[i];
    if (c === '[') {
      while (sig[i] === '[') i++;
      if (sig[i] === 'L') i = sig.indexOf(';', i);
      i++;
      return 'L';
    }
    if (c === 'L') {
      i = sig.indexOf(';', i) + 1;
      return 'L';
    }
    i++;
    return c;
  };
  while (sig[i] !== ')') params.push(one());
  i++;
  return { params, ret: one() };
}

/** JNI short name: Java_<class>_<method>, with JNI's escapes. */
export function mangle(className, method) {
  const esc = (s) => {
    let out = '';
    for (const ch of s) {
      const c = ch.codePointAt(0);
      if (ch === '/') out += '_';
      else if (ch === '_') out += '_1';
      else if (ch === ';') out += '_2';
      else if (ch === '[') out += '_3';
      else if ((c >= 48 && c <= 57) || (c >= 65 && c <= 90) || (c >= 97 && c <= 122)) out += ch;
      else if (c > 0xffff) {
        const s16 = String.fromCodePoint(c);
        for (const u of [s16.charCodeAt(0), s16.charCodeAt(1)]) out += '_0' + u.toString(16).padStart(4, '0');
      } else out += '_0' + c.toString(16).padStart(4, '0');
    }
    return out;
  };
  return `Java_${esc(className)}_${esc(method)}`;
}

/**
 * Creates the bridge. `natives` is the very object given to cheerpjInit. Call `load(lib, loader,
 * module)` from a native once the library's Java side is ready: it runs JNI_OnLoad.
 */
export function createMotuJni({ natives, log = (...a) => console.log('[motu-jni]', ...a), trace = false,
  traceNatives = false, profile = false }) {
  let M = null;       // the emscripten module
  let lib = null;     // CheerpJ's library handle
  let J = null;       // dev.motu.android.web.MotuJni
  let loader = null;  // the class loader the library was loaded from

  const refs = [undefined];
  const kinds = [0];  // 0 free, 1 local, 2 global, 3 weak
  const freeList = [];
  const frames = [];
  let pending = null;

  const methods = [null];  // id -> { member, params, ret, name, isStatic, cls }
  const fields = [null];   // id -> { member, type, name, isStatic }
  const pinned = new Map(); // wasm pointer -> the Java array its elements were copied from
  const direct = new WeakMap(); // Java buffer -> wasm pointer of its bytes
  const nameOf = new WeakMap(); // Class -> internal name
  const warned = new Set();
  const stats = { natives: 0, upcalls: 0 };

  // `profile`: where a request's time goes, split by the phase the renderer says it is in (mark()).
  //   natives / nativeMs   Java→native calls, and the wall time of the OUTERMOST ones (nested natives,
  //                        reached through an upcall, are counted but their time is inside upcallMs)
  //   upcalls / upcallMs   bridge calls that went into Java (await), outermost within a native
  //   syncOps              bridge calls answered in JS alone (refs, strings, exceptions, array copies)
  //   top                  natives by wall time
  // nativeMs − upcallMs is the time spent in wasm and in the bridge's own JS.
  const prof = { phase: '', phases: new Map(), depth: 0, upDepth: 0 };
  const bucket = () => {
    let b = prof.phases.get(prof.phase);
    if (!b) prof.phases.set(prof.phase, (b = { natives: 0, sync: 0, nativeMs: 0, upcalls: 0, upcallMs: 0, syncOps: 0, wallMs: 0, top: new Map() }));
    return b;
  };
  let phaseStart = performance.now();
  const profiler = {
    mark(phase) {
      const now = performance.now();
      bucket().wallMs += now - phaseStart;
      phaseStart = now;
      prof.phase = phase;
    },
    take() {
      profiler.mark(prof.phase);
      const out = {};
      for (const [k, b] of prof.phases) {
        out[k || '(between)'] = { ...b, nativeMs: +b.nativeMs.toFixed(1), upcallMs: +b.upcallMs.toFixed(1), wallMs: +b.wallMs.toFixed(1),
          top: [...b.top].sort((x, y) => y[1].ms - x[1].ms).slice(0, 8).map(([k2, v]) => `${shortName(k2)} ×${v.n} ${v.ms.toFixed(1)}ms`) };
      }
      prof.phases.clear();
      return out;
    },
  };

  // ------------------------------------------------------------------------------------------- refs
  const newRef = (v, kind = 1) => {
    if (v === null || v === undefined) return 0;
    const h = freeList.length ? freeList.pop() : refs.length;
    refs[h] = v;
    kinds[h] = kind;
    if (kind === 1 && frames.length) frames[frames.length - 1].push(h);
    return h;
  };
  const del = (h) => {
    if (!h || !kinds[h]) return;
    refs[h] = undefined;
    kinds[h] = 0;
    freeList.push(h);
  };
  const get = (h) => (h ? refs[h] : null);
  const pushFrame = () => frames.push([]);
  const popFrame = () => {
    const f = frames.pop() || [];
    for (const h of f) if (kinds[h] === 1) del(h);
  };

  // ---------------------------------------------------------------------------------------- memory
  const cstr = (p) => {
    const H = M.HEAPU8;
    let end = p;
    while (H[end]) end++;
    return decodeMutf8(H.subarray(p, end));
  };
  const malloc = (n) => M._malloc(Math.max(1, n));

  // Java's modified UTF-8: U+0000 is C0 80, supplementary characters are two 3-byte surrogates.
  function decodeMutf8(bytes) {
    let s = '';
    for (let i = 0; i < bytes.length; ) {
      const a = bytes[i++];
      if (a < 0x80) s += String.fromCharCode(a);
      else if ((a & 0xe0) === 0xc0) s += String.fromCharCode(((a & 0x1f) << 6) | (bytes[i++] & 0x3f));
      else {
        const b = bytes[i++], c = bytes[i++];
        s += String.fromCharCode(((a & 0x0f) << 12) | ((b & 0x3f) << 6) | (c & 0x3f));
      }
    }
    return s;
  }
  function encodeMutf8(s) {
    const out = [];
    for (let i = 0; i < s.length; i++) {
      const c = s.charCodeAt(i);
      if (c !== 0 && c < 0x80) out.push(c);
      else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
      else out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
    }
    return Uint8Array.from(out);
  }

  // A primitive as raw 64 bits: two ints (low, high) — how MotuJni receives and returns primitives.
  const scratch = new DataView(new ArrayBuffer(8));
  function toBits(type, v, out, i) {
    switch (type) {
      case 'Z': scratch.setBigInt64(0, v ? 1n : 0n, true); break;
      case 'J': scratch.setBigInt64(0, BigInt.asIntN(64, BigInt(v)), true); break;
      case 'F': scratch.setFloat32(0, v, true); scratch.setInt32(4, 0, true); break;
      case 'D': scratch.setFloat64(0, v, true); break;
      default: scratch.setBigInt64(0, BigInt(v | 0), true); break;
    }
    out[2 * i] = scratch.getInt32(0, true);
    out[2 * i + 1] = scratch.getInt32(4, true);
  }
  // Raw bits back to the value a wasm import returns: i32 for ints, BigInt for J, number for F/D.
  function fromBits(type, out) {
    scratch.setInt32(0, out[0], true);
    scratch.setInt32(4, out[1], true);
    switch (type) {
      case 'J': return scratch.getBigInt64(0, true);
      case 'F': return scratch.getFloat32(0, true);
      case 'D': return scratch.getFloat64(0, true);
      case 'Z': return out[0] ? 1 : 0;
      default: return out[0];
    }
  }

  // jvalue array in wasm memory (8 bytes per slot) -> raw bits + objects, for MotuJni.invoke.
  function readArgs(params, ptr) {
    const prims = new Int32Array(2 * params.length);
    const objs = new Array(params.length).fill(null);
    params.forEach((t, i) => {
      const a = ptr + 8 * i;
      if (t === 'L') objs[i] = get(M.HEAP32[a >> 2]);
      else {
        let v;
        switch (t) {
          case 'Z': v = M.HEAPU8[a]; break;
          case 'B': v = M.HEAP8[a]; break;
          case 'C': v = M.HEAPU16[a >> 1]; break;
          case 'S': v = M.HEAP16[a >> 1]; break;
          case 'I': v = M.HEAP32[a >> 2]; break;
          case 'J': v = M.HEAP64[a >> 3]; break;
          case 'F': v = M.HEAPF32[a >> 2]; break;
          case 'D': v = M.HEAPF64[a >> 3]; break;
        }
        toBits(t, v, prims, i);
      }
    });
    return { prims, objs };
  }

  // A value a wasm import returns for type t when nothing is there (an exception is pending).
  const none = (t) => (t === 'J' ? 0n : 0);

  // Anything thrown by a call into Java: keep a Java exception as is; turn a JS error into one.
  async function pend(e) {
    if (traceNatives) console.log('[motu-jni] pend from', new Error().stack.split('\n').slice(2, 5).join(' <- '), '::', e?.message ?? '');
    if (e instanceof Error) {
      log('JS error inside the bridge:', e);
      try {
        const RE = await lib.java.lang.RuntimeException;
        pending = await new RE(`motu JNI bridge: ${e.message}`);
      } catch (e2) {
        pending = e2;
      }
    } else pending = e;
  }

  // Reference arguments travel as one Object[]. A JS array converts to it — unless an element is a
  // Java primitive array, which JS sees as a typed array and which CheerpJ will not take as an element
  // (measured: OutputStream.write(byte[],int,int) refused). Then the Object[] is built in Java, one
  // element at a time, where a typed array is an accepted Object argument.
  const ARRAY_KIND = new Map([[Uint8Array, 'Z'], [Int8Array, 'B'], [Uint16Array, 'C'], [Int16Array, 'S'],
    [Int32Array, 'I'], [BigInt64Array, 'J'], [Float32Array, 'F'], [Float64Array, 'D']]);
  let objectClass = null;
  async function javaObjects(objs) {
    if (!objs.some((o) => ArrayBuffer.isView(o))) return objs;
    objectClass ??= await classOf('java/lang/Object');
    const arr = await J.newObjectArray(objs.length, objectClass, null);
    for (let i = 0; i < objs.length; i++) {
      const o = objs[i];
      if (o === null) continue;
      if (ArrayBuffer.isView(o)) await J[`set${ARRAY_KIND.get(o.constructor)}`](arr, i, o);
      else await J.setElement(arr, i, o);
    }
    return arr;
  }

  async function classOf(internal) {
    const c = await J.findClass(loader, internal);
    nameOf.set(c, internal);
    return c;
  }
  async function internalName(c) {
    let n = nameOf.get(c);
    if (!n) {
      n = await J.className(c);
      nameOf.set(c, n);
    }
    return n;
  }

  // ------------------------------------------------------------------------------- the JNIEnv imports
  const bridge = {
    stats,
    fatal(p) {
      const msg = typeof p === 'number' ? cstr(p) : String(p);
      log('FATAL', msg);
      throw new Error(`motu JNI fatal: ${msg}`);
    },

    async findClass(p) {
      const name = cstr(p);
      try {
        return newRef(await classOf(name));
      } catch (e) {
        if (trace) log('FindClass failed', name);
        await pend(e);
        return 0;
      }
    },

    async methodId(cls, nameP, sigP, isStatic) {
      const c = get(cls), name = cstr(nameP), sig = cstr(sigP);
      const member = await J.method(c, name, sig, !!isStatic);
      if (!member) {
        const NSME = await lib.java.lang.NoSuchMethodError;
        pending = await new NSME(`${await internalName(c)}.${name}${sig}`);
        return 0;
      }
      const { params, ret } = parseSig(sig);
      methods.push({ member, params, ret, name, isStatic: !!isStatic });
      return methods.length - 1;
    },

    async fieldId(cls, nameP, sigP, isStatic) {
      const c = get(cls), name = cstr(nameP), sig = cstr(sigP);
      const member = await J.field(c, name, sig, !!isStatic);
      if (!member) {
        const NSFE = await lib.java.lang.NoSuchFieldError;
        pending = await new NSFE(`${await internalName(c)}.${name}`);
        return 0;
      }
      const type = sig[0] === '[' ? 'L' : sig[0];
      fields.push({ member, type, name, isStatic: !!isStatic });
      return fields.length - 1;
    },

    async getField(h, fid) {
      const f = fields[fid];
      const out = new Int32Array(2);
      try {
        const r = await J.get(f.member, f.isStatic ? null : get(h), out);
        return f.type === 'L' ? newRef(r) : fromBits(f.type, out);
      } catch (e) {
        await pend(e);
        return none(f.type);
      }
    },

    async setField(h, fid, v) {
      const f = fields[fid];
      const bits = new Int32Array(2);
      if (f.type !== 'L') toBits(f.type, v, bits, 0);
      try {
        await J.set(f.member, f.isStatic ? null : get(h), bits[0], bits[1], f.type === 'L' ? get(v) : null);
      } catch (e) {
        await pend(e);
      }
    },

    async call(kind, target, mid, argsPtr) {
      const m = methods[mid];
      stats.upcalls++;
      const { prims, objs } = readArgs(m.params, argsPtr);
      const out = new Int32Array(2);
      try {
        const self = kind === CALL.STATIC || kind === CALL.NEW ? null : get(target);
        const r = await J.invoke(m.member, self, prims, await javaObjects(objs), out);
        if (kind === CALL.NEW || m.ret === 'L') return newRef(r);
        return m.ret === 'V' ? 0 : fromBits(m.ret, out);
      } catch (e) {
        let text = e?.message;
        try { text ??= await e?.getMessage?.(); } catch {}
        {
          // CheerpJ refused the JS→Java call itself: say which upcall and what it was handed.
          const kindOf = (o) => (o === null ? 'null' : ArrayBuffer.isView(o) ? o.constructor.name
            : typeof o === 'object' ? (o.constructor?.name ?? 'javaobj') : typeof o);
          console.log(`[motu-jni] invoke refused: ${m.name}(${m.params.join('')})${m.ret} self=${kindOf(kind === CALL.STATIC ? null : get(target))} objs=[${objs.map(kindOf).join(', ')}]`);
        }
        await pend(e);
        return kind === CALL.NEW ? 0 : none(m.ret);
      }
    },

    ref(op, a, b) {
      switch (op) {
        case REF.NEW_LOCAL: return newRef(get(a), 1);
        case REF.NEW_GLOBAL: return newRef(get(a), 2);
        case REF.NEW_WEAK: return newRef(get(a), 3);
        case REF.DELETE: del(a); return 0;
        case REF.SAME: return get(a) === get(b) ? 1 : 0;
        case REF.TYPE: return kinds[a] || 0;
        case REF.PUSH: pushFrame(); return 0;
        case REF.POP: {
          const keep = get(a);
          popFrame();
          return newRef(keep);
        }
      }
      throw new Error(`ref op ${op}`);
    },

    string(op, a, b, c, d) {
      switch (op) {
        case STR.NEW_UTF: return newRef(cstr(a));
        case STR.NEW_UTF16: return newRef(String.fromCharCode(...M.HEAPU16.subarray(a >> 1, (a >> 1) + b)));
        case STR.LENGTH: return String(get(a)).length;
        case STR.UTF_LENGTH: return encodeMutf8(String(get(a))).length;
        case STR.GET_UTF: {
          const bytes = encodeMutf8(String(get(a)));
          const p = malloc(bytes.length + 1);
          M.HEAPU8.set(bytes, p);
          M.HEAPU8[p + bytes.length] = 0;
          return p;
        }
        case STR.GET_UTF16: {
          const s = String(get(a));
          const p = malloc(2 * s.length + 2);
          for (let i = 0; i < s.length; i++) M.HEAPU16[(p >> 1) + i] = s.charCodeAt(i);
          M.HEAPU16[(p >> 1) + s.length] = 0;
          return p;
        }
        case STR.REGION: {
          const s = String(get(a));
          for (let i = 0; i < c; i++) M.HEAPU16[(d >> 1) + i] = s.charCodeAt(b + i);
          return 0;
        }
        case STR.UTF_REGION: {
          const bytes = encodeMutf8(String(get(a)).substr(b, c));
          M.HEAPU8.set(bytes, d);
          M.HEAPU8[d + bytes.length] = 0;
          return 0;
        }
      }
      throw new Error(`string op ${op}`);
    },

    async array(op, a, b, c, d) {
      try {
        switch (op) {
          case ARR.LENGTH: {
            const x = get(a);
            if (b === 1) return await J.capacity(x); // a direct buffer's capacity
            return ArrayBuffer.isView(x) ? x.length : await J.length(x);
          }
          case ARR.NEW: return newRef(await J.newPrimitiveArray(a, b)); // a Java array (see MotuJni)
          case ARR.GET_ELEMENTS: {
            const x = get(a);
            const p = malloc(x.byteLength);
            M.HEAPU8.set(new Uint8Array(x.buffer, x.byteOffset, x.byteLength), p);
            pinned.set(p, x);
            return p;
          }
          case ARR.RELEASE_ELEMENTS: {
            const x = pinned.get(b) || get(a);
            if (c !== 2) new Uint8Array(x.buffer, x.byteOffset, x.byteLength).set(M.HEAPU8.subarray(b, b + x.byteLength));
            if (c !== 1) {
              pinned.delete(b);
              M._free(b);
            }
            return 0;
          }
          case ARR.GET_REGION: {
            const x = get(a), el = x.BYTES_PER_ELEMENT;
            M.HEAPU8.set(new Uint8Array(x.buffer, x.byteOffset + b * el, c * el), d);
            return 0;
          }
          case ARR.SET_REGION: {
            const x = get(a), el = x.BYTES_PER_ELEMENT;
            new Uint8Array(x.buffer, x.byteOffset + b * el, c * el).set(M.HEAPU8.subarray(d, d + c * el));
            return 0;
          }
          case ARR.NEW_OBJECT: return newRef(await J.newObjectArray(a, get(b), get(c)));
          case ARR.GET_OBJECT: return newRef(await J.getElement(get(a), b));
          case ARR.SET_OBJECT: await J.setElement(get(a), b, get(c)); return 0;
        }
      } catch (e) {
        await pend(e);
        return 0;
      }
      throw new Error(`array op ${op}`);
    },

    exception(op, a) {
      switch (op) {
        case EXC.THROW: pending = get(a); return 0;
        case EXC.CHECK: return pending ? 1 : 0;
        case EXC.OCCURRED: return newRef(pending);
        case EXC.CLEAR: pending = null; return 0;
        case EXC.DESCRIBE: console.log('[motu-jni] pending exception:', pending); return 0; // (a Java proxy: String() of it throws)
      }
      throw new Error(`exception op ${op}`);
    },

    async asyncOp(op, a, b) {
      try {
        switch (op) {
          case ASYNC.THROW_NEW: pending = await J.newThrowable(get(a), cstr(b)); return 0;
          case ASYNC.OBJECT_CLASS: {
            const o = get(a);
            if (typeof o === 'string') return newRef(await classOf('java/lang/String'));
            return newRef(await o.getClass());
          }
          case ASYNC.IS_INSTANCE: return a === 0 ? 1 : (await get(b).isInstance(get(a))) ? 1 : 0;
          case ASYNC.SUPERCLASS: return newRef(await get(a).getSuperclass());
          case ASYNC.ASSIGNABLE: return (await get(b).isAssignableFrom(get(a))) ? 1 : 0;
          case ASYNC.ALLOC: throw new Error('AllocObject');
        }
      } catch (e) {
        await pend(e);
        return 0;
      }
      throw new Error(`async op ${op}`);
    },

    // A Java buffer's address: its bytes, copied once into wasm memory (fonts are read this way).
    async directAddress(h) {
      const b = get(h);
      if (!b) return 0;
      let p = direct.get(b);
      if (p === undefined) {
        const bytes = await J.bufferBytes(b);
        p = malloc(bytes.length);
        M.HEAPU8.set(new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.length), p);
        direct.set(b, p);
      }
      return p;
    },

    // A buffer over wasm memory: Java gets a copy, taken now.
    async newDirect(address, capacity) {
      const bytes = new Int8Array(capacity);
      bytes.set(M.HEAP8.subarray(address, address + capacity));
      return newRef(await J.wrap(bytes));
    },

    async registerNatives(cls, methodsPtr, n) {
      const c = get(cls);
      const className = await internalName(c);
      const classRef = newRef(c, 2);
      for (let i = 0; i < n; i++) {
        const p = methodsPtr + 12 * i; // { const char* name; const char* signature; void* fnPtr; }
        const name = cstr(M.HEAPU32[p >> 2]);
        const sig = cstr(M.HEAPU32[(p + 4) >> 2]);
        const fn = M.HEAPU32[(p + 8) >> 2];
        install(className, classRef, name, sig, fn);
      }
      return 0;
    },
  };

  // ------------------------------------------------------------------------- natives, as CheerpJ sees them
  const overloads = new Map(); // short name -> [{ params, ret, fn, classRef }]
  const promising = new Map();

  function install(className, classRef, name, sig, fnPtr) {
    const key = mangle(className, name);
    const { params, ret } = parseSig(sig);
    let list = overloads.get(key);
    if (!list) {
      list = [];
      overloads.set(key, list);
      natives[key] = (lib0, ...args) => dispatch(key, list, args);
    }
    list.push({ params, ret, fnPtr, classRef, sig, sync: syncFns.has(fnPtr) });
  }

  const fits = (t, v) => {
    switch (t) {
      case 'J': return typeof v === 'bigint';
      case 'Z': return typeof v === 'boolean' || typeof v === 'number';
      case 'L': return v === null || typeof v === 'object' || typeof v === 'string' || typeof v === 'function';
      default: return typeof v === 'number';
    }
  };

  function choose(list, args) {
    for (const o of list) {
      for (const instance of [false, true]) {
        const a = instance ? args.slice(1) : args;
        if (a.length === o.params.length && o.params.every((t, i) => fits(t, a[i]))) return { o, instance };
      }
    }
    return null;
  }

  // ?natives: every Java→native call, logged synchronously as it starts (console.log reaches DevTools
  // even when the page then freezes in a loop). A run of the same native is folded into one line with a
  // count, logged again every 1000 calls, so a native called in a loop shows as a rising count and a
  // loop that calls no native at all shows as the last line before the silence.
  let lastNative = null;
  let lastCount = 0;
  const shortName = (k) => k.replace(/^Java_/, '').replace(/_00024_00024robo_00024_00024/, '.').replace(/_00024nativeBinding$/, '');
  const showArg = (a) => (typeof a === 'bigint' ? `${a}n` : typeof a === 'object' && a !== null ? 'obj' : String(a).slice(0, 40));
  function noteNative(key, args) {
    if (key === lastNative) {
      lastCount++;
      if (lastCount % 1000 === 0) console.log(`[motu-native] ${shortName(key)} ×${lastCount} (still repeating)`);
      return;
    }
    if (lastCount > 1) console.log(`[motu-native] ${shortName(lastNative)} ×${lastCount}`);
    lastNative = key;
    lastCount = 1;
    console.log(`[motu-native] #${stats.natives} ${shortName(key)}(${args.map(showArg).join(', ')})`);
  }

  // A native is entered one of two ways. SYNC: the raw table function, a plain wasm call, for a native
  // that sync-natives.mjs proved can never reach a suspending import (it never calls back into Java).
  // ASYNC: through WebAssembly.promising, so its upcalls can suspend. CheerpJ takes either: a value,
  // or a promise of one. The sync way costs no JSPI round trip.
  function dispatch(key, list, args) {
    stats.natives++;
    if (traceNatives) noteNative(key, args);
    const pick = choose(list, args);
    if (!pick) return noOverload(key, args);
    if (!profile) return pick.o.sync ? callSync(key, pick, args) : callAsync(key, pick, args);
    const b = bucket();
    b.natives++;
    if (pick.o.sync) b.sync++;
    const outer = prof.depth === 0;
    prof.depth++;
    const t = performance.now();
    const done = () => {
      prof.depth--;
      if (outer) {
        const ms = performance.now() - t;
        b.nativeMs += ms;
        const e = b.top.get(key) || { n: 0, ms: 0 };
        e.n++;
        e.ms += ms;
        b.top.set(key, e);
      }
    };
    if (pick.o.sync) {
      try { return callSync(key, pick, args); } finally { done(); }
    }
    return callAsync(key, pick, args).finally(done);
  }

  async function noOverload(key, args) {
    await pend(new Error(`no overload of ${key} takes (${args.map((a) => typeof a).join(', ')})`));
    const e = pending;
    pending = null;
    throw e;
  }

  function wasmArgsOf(o, instance, args) {
    const a = instance ? args.slice(1) : args;
    const wasmArgs = [M._motu_jni_env(), instance ? newRef(args[0]) : o.classRef];
    o.params.forEach((t, i) => {
      const v = a[i];
      switch (t) {
        case 'J': wasmArgs.push(BigInt(v)); break;
        case 'Z': wasmArgs.push(v ? 1 : 0); break;
        case 'L': wasmArgs.push(newRef(v)); break;
        default: wasmArgs.push(v); break;
      }
    });
    return wasmArgs;
  }

  function resultOf(o, r) {
    switch (o.ret) {
      case 'V': return undefined;
      case 'J': return Number(BigInt.asIntN(64, BigInt(r))); // CheerpJ takes a long back as a Number
      case 'Z': return r !== 0;
      case 'L': return get(r);
      default: return r;
    }
  }

  const raw = new Map();
  function callSync(key, { o, instance }, args) {
    let f = raw.get(o.fnPtr);
    if (!f) raw.set(o.fnPtr, (f = M.wasmTable.get(o.fnPtr)));
    pushFrame();
    let result;
    try {
      if (trace) log('->', key, o.sig, '(sync)');
      result = resultOf(o, f(...wasmArgsOf(o, instance, args)));
    } catch (e) {
      // Only a C++ exception or a trap gets here; turning it into a Java exception needs Java (async).
      popFrame();
      return pend(e).then(() => { const p = pending; pending = null; throw p; });
    }
    popFrame();
    if (pending) { // a sync native may still Throw() an exception object it was handed
      const e = pending;
      pending = null;
      throw e;
    }
    return result;
  }

  async function callAsync(key, { o, instance }, args) {
    let f = promising.get(o.fnPtr);
    if (!f) {
      f = WebAssembly.promising(M.wasmTable.get(o.fnPtr));
      promising.set(o.fnPtr, f);
    }
    pushFrame();
    let result;
    try {
      const wasmArgs = wasmArgsOf(o, instance, args);
      if (trace) log('->', key, o.sig);
      result = resultOf(o, await f(...wasmArgs));
    } catch (e) {
      await pend(e);
    } finally {
      popFrame();
    }
    if (pending) {
      const e = pending;
      pending = null;
      throw e;
    }
    return result;
  }

  // profile: every bridge call timed; one that returns a promise went into Java.
  if (profile) {
    for (const [k, fn] of Object.entries(bridge)) {
      if (typeof fn !== 'function' || k === 'fatal') continue;
      bridge[k] = (...a) => {
        const b = bucket();
        const r = fn(...a);
        if (!(r instanceof Promise)) { b.syncOps++; return r; }
        b.upcalls++;
        const timed = prof.depth === 1 && prof.upDepth === 0; // nested time is already inside this one
        prof.upDepth++;
        const t = performance.now();
        return r.finally(() => { prof.upDepth--; if (timed) b.upcallMs += performance.now() - t; });
      };
    }
  }

  // ?trace: every JNIEnv call into the bridge, with its arguments and result (pending exceptions too).
  if (trace) {
    for (const [k, fn] of Object.entries(bridge)) {
      if (typeof fn !== 'function' || k === 'fatal') continue;
      bridge[k] = (...a) => {
        const show = (r) => {
          const extra = k === 'findClass' || k === 'methodId' || k === 'fieldId'
            ? ' ' + a.slice(k === 'findClass' ? 0 : 1, k === 'findClass' ? 1 : 3).map((p) => cstr(p)).join(' ') : '';
          log(`${k}(${a.join(',')})${extra} -> ${r}${pending ? ' [pending]' : ''}`);
          return r;
        };
        const r = fn(...a);
        return r instanceof Promise ? r.then(show) : show(r);
      };
    }
  }

  // ------------------------------------------------------------------------------------------ load
  // syncFns: the function pointers sync-natives.mjs proved never suspend (motu_native.sync.json); empty
  // means every native goes through JSPI, as before.
  let syncFns = new Set();
  async function load(libArg, loaderArg, moduleArg, sync = []) {
    syncFns = new Set(sync);
    lib = libArg;
    loader = loaderArg;
    M = moduleArg;
    M.motuJni = bridge;
    J = await lib.dev.motu.android.web.MotuJni;
    pushFrame();
    let r;
    try {
      r = await M._motu_jni_onload();
    } finally {
      popFrame();
    }
    if (pending) {
      const e = pending;
      pending = null;
      throw e;
    }
    const all = [...overloads.values()].flat();
    log(`JNI_OnLoad returned ${r}; ${overloads.size} natives registered, ${all.filter((o) => o.sync).length} of ${all.length} entry points called synchronously`);
    return r;
  }

  return { bridge, load, natives, overloads, stats, profiler };
}
