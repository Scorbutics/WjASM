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
for f in "$S"/jit/hotspot/* "$S/jit/jit_module.h" "$S/jit/jit_leaf.h"; do cmp -s "$f" "$Z/${f##*/}" || cp "$f" "$Z/"; done  # what did not change is not rebuilt
# The translator itself (it uses the C++ library), and the leaves (with vectors): objects of their own, handed to
# the final link.
source "$HOME/emsdk/emsdk_env.sh" > /dev/null 2>&1
mkdir -p "$S/build/jit"
for f in bytecode_jit jit_module; do
  em++ -std=c++17 -O2 -pthread -fno-exceptions -fno-rtti -c "$S/jit/$f.cpp" -o "$S/build/jit/$f.o"
done
em++ -std=c++17 -O3 -msimd128 -pthread -fno-exceptions -fno-rtti -c "$S/jit/jit_leaf.cpp" -o "$S/build/jit/jit_leaf.o"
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
# The link: a table that can grow, and the JS that instantiates compiled code on each thread.
python3 - "$S/build.sh" <<'EOF'
import sys
p = sys.argv[1]; s = open(p).read()
if 'jit/jit_install.js' in s:
    print('jit: build.sh already links it'); sys.exit(0)
a = '--js-library $S/snap/snap.js'
assert s.count(a) == 1
s = s.replace(a, a + ' -sALLOW_TABLE_GROWTH --js-library $S/jit/jit_install.js $S/build/jit/bytecode_jit.o $S/build/jit/jit_module.o $S/build/jit/jit_leaf.o')
open(p, 'w').write(s)
print('jit: build.sh links jit/jit_install.js with a growable table')
EOF
