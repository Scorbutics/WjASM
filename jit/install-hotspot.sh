#!/usr/bin/env bash
# Puts the JIT tier (docs/jit.md) into HotSpot's cpu/zero, and hooks it where AOT code is installed: a
# method AOT did not compile goes to Jit::entry_for. Idempotent. deps/jdksrc is shared with other builds:
# run it only when none runs (motu's wjasm/bench/app-site.sh check), then build (aot/install-gen.sh's two steps).
#   jit/install-hotspot.sh
set -euo pipefail
S="$(cd "$(dirname "$0")/.." && pwd)"
Z="$S/deps/jdksrc/src/hotspot/cpu/zero"
# In HotSpot: the tier (no C++ library: HotSpot's objects may not use the global operator new) and the
# translator's C interface.
for f in "$S"/jit/hotspot/* "$S/jit/jit_module.h"; do cmp -s "$f" "$Z/${f##*/}" || cp "$f" "$Z/"; done  # what did not change is not rebuilt
# The translator itself (it uses the C++ library): objects of their own, handed to the final link.
source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
mkdir -p "$S/build/jit"
for f in bytecode_jit jit_module; do
  em++ -std=c++17 -O2 -pthread -fno-exceptions -fno-rtti -c "$S/jit/$f.cpp" -o "$S/build/jit/$f.o"
done
python3 - "$Z/aot_zero.cpp" <<'EOF'
import sys
p = sys.argv[1]; s = open(p).read()
if 'Jit::entry_for' in s:
    print('jit: aot_zero.cpp already hooked'); sys.exit(0)
def rep(a, b):
    global s
    assert s.count(a) == 1, a
    s = s.replace(a, b)
rep('#include "aot_zero.hpp"\n', '#include "aot_zero.hpp"\n#include "jit_zero.hpp"\n')
rep('  if (aot_state == 0 || m->is_native() || m->is_abstract()) return nullptr;\n',
    '  if (m->is_native() || m->is_abstract()) return nullptr;\n  if (aot_state == 0) return Jit::entry_for(m);  // the JIT tier, when on\n')
rep('''                         mismatch->signature, mismatch->code_size, m->code_size(), mismatch->hash, hash);
  }
  return nullptr;
}''', '''                         mismatch->signature, mismatch->code_size, m->code_size(), mismatch->hash, hash);
  }
  return Jit::entry_for(m);  // not AOT-compiled: the JIT tier, when on
}''')
open(p, 'w').write(s)
print('jit: aot_zero.cpp hooked')
EOF
# The policy: the interpreter's entry and back-edge counts (aot_profile) go to the JIT too.
python3 - "$Z/aot_zero.hpp" <<'EOF2'
import sys
p = sys.argv[1]; s = open(p).read()
if 'jit_count' in s:
    print('jit: aot_zero.hpp already counts'); sys.exit(0)
a = """inline void aot_profile(Method* m, bool backedge) {
  if (Aot::profile_state != 0) Aot::profile_count(m, backedge);
}"""
assert s.count(a) == 1
s = s.replace(a, """// The JIT's counts (jit_zero.cpp): a method hot enough is compiled.
extern volatile int jit_counting;
void jit_count(Method* m, bool backedge);

inline void aot_profile(Method* m, bool backedge) {
  if (Aot::profile_state != 0) Aot::profile_count(m, backedge);
  if (jit_counting) jit_count(m, backedge);
}""")
open(p, 'w').write(s)
print('jit: aot_zero.hpp counts for the JIT')
EOF2
# The interpreter's variants apart: main_loop held all four (JVMTI events or not, bytecodes rewritten or not),
# 338 KB of wasm for the one that runs, which V8 spent 4-5 s optimising while the app launched. It is wasm-opt
# that merges them, at the link, as functions with one caller, whatever clang's noinline says: the three that
# do not run are reached through a pointer the compiler cannot see through.
python3 - "$Z/zeroInterpreter_zero.cpp" <<'EOF3'
import sys
p = sys.argv[1]; s = open(p).read()
if 'wjasm_other_run' in s:
    print('jit: main_loop already has one interpreter'); sys.exit(0)
for v in ('<true, true>', '<true, false>', '<false, false>'):
    a = '        BytecodeInterpreter::run%s(istate);' % v
    assert s.count(a) == 1, a
    s = s.replace(a, '        { static void (*volatile wjasm_other_run)(interpreterState) = &BytecodeInterpreter::run%s; wjasm_other_run(istate); }' % v)
open(p, 'w').write(s)
print('jit: main_loop has one interpreter')
EOF3
# Recursive fast locking: the compiled code pushes an object it holds again on the thread's lock stack, as C1's
# does, and the runtime must then read such a run as C1's platforms do (else a recursive lock inflates the object).
python3 - "$Z/vm_version_zero.hpp" <<'EOF4'
import sys
p = sys.argv[1]; s = open(p).read()
if 'supports_recursive_fast_locking' in s:
    print('jit: vm_version_zero.hpp already has recursive fast locking'); sys.exit(0)
a = '  constexpr static bool supports_stack_watermark_barrier() { return true; }\n'
assert s.count(a) == 1
s = s.replace(a, a + '  constexpr static bool supports_recursive_fast_locking() { return true; }\n')
open(p, 'w').write(s)
print('jit: vm_version_zero.hpp has recursive fast locking')
EOF4
# The VM's barriers. wasm has one fence, atomic.fence, which V8 compiles to an mfence on x86: 19 ns on a cloud Xeon,
# in every allocation and every interpreted return (their storestore), where C++ for x86 needs no instruction. So
# they ask what machine this is (jit_order.inline.hpp). Weakly ordered, or -Djit.order=false: the fence, as before.
python3 - "$S/deps/jdksrc/src/hotspot/os_cpu/linux_zero/orderAccess_linux_zero.hpp" <<'EOF5'
import sys
p = sys.argv[1]; s = open(p).read()
if 'wjasm_weak_memory' in s:
    print('jit: orderAccess_linux_zero.hpp already asks the machine'); sys.exit(0)
a = '#else              // ----------------------------------------------------\n'
assert s.count(a) == 1
s = s.replace(a, """#elif defined(__wasm__) // -----------------------------------------------

// cpu/zero/jit_order.inline.hpp (jit/hotspot): 0 on a machine with x86's order, where only a store and a later
// load need an instruction: a locked exchange, half an mfence's price. The branch also keeps wasm-opt and V8 from
// moving memory accesses across.
extern "C" int wjasm_weak_memory;
extern __thread int wjasm_barrier_word;
#define LIGHT_MEM_BARRIER do { __asm __volatile ("":::"memory"); if (wjasm_weak_memory != 0) __sync_synchronize(); } while (0)
#define FULL_MEM_BARRIER  do { if (wjasm_weak_memory != 0) __sync_synchronize(); else (void) __atomic_exchange_n(&wjasm_barrier_word, 1, __ATOMIC_SEQ_CST); } while (0)

""" + a)
open(p, 'w').write(s)
print('jit: orderAccess_linux_zero.hpp asks the machine')
EOF5
# The link: a table that can grow, and the JS that instantiates compiled code on each thread.
python3 - "$S/build.sh" <<'EOF'
import sys
p = sys.argv[1]; s = open(p).read()
if 'jit/jit_install.js' in s:
    print('jit: build.sh already links it'); sys.exit(0)
a = '--js-library $S/snap/snap.js'
assert s.count(a) == 1
s = s.replace(a, a + ' -sALLOW_TABLE_GROWTH --js-library $S/jit/jit_install.js $S/build/jit/bytecode_jit.o $S/build/jit/jit_module.o')
open(p, 'w').write(s)
print('jit: build.sh links jit/jit_install.js with a growable table')
EOF
