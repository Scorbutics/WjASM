#!/usr/bin/env python3
"""Every shape snap_ffi.c (gen_ffi.py) calls, called: its arguments and result checked, and what it must not call.

usage: test-ffi.py [gen_ffi.py] [work directory]      (needs emcc and node)
"""
import importlib.util
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
GEN = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(HERE, "gen_ffi.py")
WORK = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else os.path.join(HERE, "..", "build", "ffi-test")
spec = importlib.util.spec_from_file_location("gen", GEN)
gen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gen)
os.makedirs(WORK, exist_ok=True)
subprocess.run([sys.executable, GEN, f"{WORK}/snap_ffi.c"], check=True)

out = ["""#include <ffi.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
_Thread_local int snap_js_ffi_depth;
static int real_calls, hits; static double got;
void __wrap_ffi_call(ffi_cif*, void (*)(void), void*, void**);
void __real_ffi_call(ffi_cif* c, void (*f)(void), void* r, void** a) { real_calls++; }
"""]
rows = []
for n, (args, ret) in enumerate((a, r) for a in gen.sigs() for r in gen.RET):
    params = ", ".join(f"{gen.CT[a]} p{i}" for i, a in enumerate(args)) or "void"
    total = " + ".join(["0.0"] + [f"(double) p{i} * {i + 3}" for i in range(len(args))])
    out.append(f"static {gen.RCT[ret]} t{n}({params}) {{ hits++; got = {total}; " + ("" if ret == "v" else f"return ({gen.RCT[ret]}) (got + 1);") + " }\n")
    rows.append(f'{{(void (*)(void)) t{n}, "{"".join(args)}", \'{ret}\'}},\n')
out.append("static const struct { void (*fn)(void); const char* args; char ret; } T[] = {\n" + "".join(rows) + "};\n")
out.append("""
static ffi_type ti = {4, 4, FFI_TYPE_SINT32, 0}, tj = {8, 8, FFI_TYPE_SINT64, 0}, tf = {4, 4, FFI_TYPE_FLOAT, 0}, td = {8, 8, FFI_TYPE_DOUBLE, 0}, tv = {1, 1, FFI_TYPE_VOID, 0};
static ffi_type* type(char c) { return c == 'i' ? &ti : c == 'j' ? &tj : c == 'f' ? &tf : c == 'd' ? &td : &tv; }
// Calls T[n] with `extra` pointers before its arguments; whether it ran once, with the right values.
static int call(int n, int extra, char ret) {
  int32_t i[10]; int64_t j[10]; float f[10]; double d[10]; void* av[10]; ffi_type* at[10]; ffi_cif c; double want = 0;
  int na = (int) strlen(T[n].args);
  for (int k = 0; k < na + extra; k++) {
    char t = k < extra ? 'i' : T[n].args[k - extra]; int v = 1000 * (k + 1) + n % 97;
    i[k] = -v; j[k] = ((int64_t) v << 33) + 1; f[k] = v + 0.5f; d[k] = v + 0.25; at[k] = type(t);
    av[k] = t == 'i' ? (void*) &i[k] : t == 'j' ? (void*) &j[k] : t == 'f' ? (void*) &f[k] : (void*) &d[k];
    if (k >= extra) want += (t == 'i' ? (double) i[k] : t == 'j' ? (double) j[k] : t == 'f' ? (double) f[k] : d[k]) * (k - extra + 3);
  }
  memset(&c, 0, sizeof c); c.nargs = c.nfixedargs = (unsigned) (na + extra); c.arg_types = at; c.rtype = type(ret);
  union { int32_t i; int64_t j; float f; double d; } r; memset(&r, 0x55, sizeof r);
  hits = real_calls = 0; got = -1;
  __wrap_ffi_call(&c, T[n].fn, &r, av);
  if (hits != 1 || real_calls != 0 || got != want) return 0;
  switch (ret) { case 'i': return r.i == (int32_t) (want + 1); case 'j': return r.j == (int64_t) (want + 1); case 'f': return r.f == (float) (want + 1); case 'd': return r.d == want + 1; default: return 1; }
}
int main(void) {
  int count = (int) (sizeof T / sizeof T[0]), ok = 0, skipped = 0, skip_ok = 0, refused = 0;
  for (int n = 0; n < count; n++) {
    int na = (int) strlen(T[n].args), narrow = strspn(T[n].args, "ij") == (size_t) na;
    if (call(n, 0, T[n].ret)) ok++; else printf("shape %s%c is wrong\\n", T[n].args, T[n].ret);
    if (na <= (narrow ? 6 : 4)) { skipped++; if (call(n, 2, T[n].ret)) skip_ok++; else printf("shape %s%c without its first two is wrong\\n", T[n].args, T[n].ret); }
    // Another return type than the function's: not called, left to libffi.
    call(n, 0, T[n].ret == 'i' ? 'j' : 'i'); if (hits == 0 && real_calls == 1) refused++;
  }
  printf("%d of %d shapes called right, %d of %d without their first two arguments, %d of %d of another type left to libffi\\n", ok, count, skip_ok, skipped, refused, count);
  return !(ok == count && skip_ok == skipped && refused == count);
}
""")
open(f"{WORK}/test.c", "w").write("".join(out))
inc = os.path.join(HERE, "..", "deps", "libffi-wasm", "include")
subprocess.run(["emcc", "-O2", "-I", inc, "-o", f"{WORK}/test.js", f"{WORK}/test.c", f"{WORK}/snap_ffi.c", "-sINITIAL_MEMORY=64MB"], check=True)
sys.exit(subprocess.run(["node", f"{WORK}/test.js"]).returncode)
