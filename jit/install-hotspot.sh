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
# The policy: the interpreter's entries and back-edges are counted in the method itself (jit_policy.inline.hpp).
# This is written again when it changes: a tree may have an earlier one.
python3 - "$Z/aot_zero.hpp" <<'EOF2'
import re, sys
p = sys.argv[1]; s = was = open(p).read()
s = re.sub(r"// The JIT's counts \(jit_zero\.cpp\).*?(?=inline void aot_profile)", "", s, flags=re.S)
s = s.replace("  if (jit_counting) jit_count(m, backedge);\n", "")
a = """inline void aot_profile(Method* m, bool backedge) {
  if (Aot::profile_state != 0) Aot::profile_count(m, backedge);
}"""
assert s.count(a) == 1
s = s.replace(a, """// The JIT's counts (jit_zero.cpp): the interpreter's entries of a method and its back-edges, in the word of the
// Method where HotSpot has its entry for compiled callers, which Zero has none of (Method::link_method writes 0).
// Racy, and enough. At jit_trigger an entry asks jit_hot, which compiles; so does one back-edge in jit_backedges,
// once it has looked for a safepoint. jit_osr: the activation goes on in the method's compiled code.
extern volatile int jit_trigger;
extern bool jit_frames;  // the interpreter's frame in one pass (InterpreterFrame::build)
static const int jit_backedges = 64;
bool jit_hot(Method* m, address pc);
void jit_osr(interpreterState istate, JavaThread* thread);
inline int* jit_counter(Method* m) { return (int*) ((address) m + in_bytes(Method::from_compiled_offset())); }
inline int jit_count(Method* m) { unsigned* c = (unsigned*) jit_counter(m); return (int) (*c = *c + 1); }
inline bool jit_entered(Method* m) { return jit_count(m) >= jit_trigger && jit_hot(m, nullptr); }
inline bool jit_backedge(Method* m) { return (jit_count(m) & (jit_backedges - 1)) == 0; }

""" + a)
if s != was:
    open(p, 'w').write(s)
    print('jit: aot_zero.hpp counts for the JIT')
EOF2
python3 - "$S/deps/jdksrc/src/hotspot/share" "$Z" <<'EOF2'
import sys
share, zero = sys.argv[1:]
def edit(p, done, reps):
    s = open(p).read()
    if done in s:
        print('jit: %s already has it' % p.split('/')[-1]); return
    for a, b in reps:
        assert s.count(a) == 1, a
        s = s.replace(a, b)
    open(p, 'w').write(s)
    print('jit: %s edited' % p.split('/')[-1])
# The count's word starts at 0. (An entry for compiled callers is never called: there are none.)
edit(share + '/oops/method.cpp', 'Uncounted', [("""  // Setup compiler entrypoint.  This is made eagerly, so we do not need
""", """#ifdef ZERO
  struct Uncounted { Method* m; ~Uncounted() { m->_from_compiled_entry = nullptr; } } uncounted = { this };  // the JIT's count (aot_zero.hpp)
#endif
  // Setup compiler entrypoint.  This is made eagerly, so we do not need
""")])
# Zero's back-edges looked for no safepoint: a loop without a call never let System.gc() begin. One in
# jit_backedges does now, and there, or at its start, an activation may go on in compiled code (do_osr);
# that code hands it back to be left as the interpreter leaves one (return_from_method).
edit(share + '/interpreter/zero/bytecodeInterpreter.cpp', 'jit_backedge', [
("if ((skip) <= 0) aot_profile(METHOD, true);", "if ((skip) <= 0 && jit_backedge(METHOD)) goto backedge;"),
("""      aot_profile(METHOD, false);
""", """      bool compiled = jit_entered(METHOD);
"""),
("""        CALL_VM(InterpreterRuntime::post_method_entry(THREAD),
                handle_exception);
      }

      goto run;
""", """        CALL_VM(InterpreterRuntime::post_method_entry(THREAD),
                handle_exception);
      }
      if (compiled) goto osr;

      goto run;
"""),
("""    case got_monitors: {
""", """    case return_from_method: goto handle_return;  // from compiled code (jit_osr)
    case got_monitors: {
"""),
("""  // An exception exists in the thread state see whether this activation can handle it
  handle_exception: {
""", """  // One back-edge in jit_backedges, taken: pc is its target.
  backedge:
    if (SafepointMechanism::should_process(THREAD)) {
      CALL_VM(at_safepoint(THREAD), handle_exception);
    }
    if (!jit_hot(METHOD, pc)) CONTINUE;
  osr:
    DECACHE_STATE();
    istate->set_msg(do_osr);
    return;

  // An exception exists in the thread state see whether this activation can handle it
  handle_exception: {
"""),
])
edit(zero + '/zeroInterpreter_zero.cpp', 'jit_osr', [
('#include "entry_zero.hpp"\n', '#include "aot_zero.hpp"\n#include "entry_zero.hpp"\n'),
("""      // Unwind the current frame
      thread->pop_zero_frame();

      // Remove any extension of the previous frame
      int extra_locals = method->max_locals() - method->size_of_parameters();
      stack->set_sp(stack->sp() + extra_locals);

      // Jump into the OSR method
      Interpreter::invoke_osr(
        method, istate->osr_entry(), istate->osr_buf(), THREAD);
      return;
""", """      // On in compiled code, in this frame; then this loop has it again.
      jit_osr(istate, thread);
      fixup_after_potential_safepoint();
"""),
])
EOF2
# A thread parks for a snapshot where it waits, and a Java loop need not: Snap.take arms every thread's poll
# (jvm_snapshot_asked, snap.c), which stays armed while it is asked, and a thread that answers its poll parks.
python3 - "$S/deps/jdksrc/src/hotspot/share/runtime" <<'EOF3'
import sys
d = sys.argv[1]
def edit(p, reps):
    s = open(p).read()
    if 'snapshot_asked' in s:
        print('jit: %s already parks for a snapshot' % p.split('/')[-1]); return
    for a, b in reps:
        assert s.count(a) == 1, a
        s = s.replace(a, b)
    open(p, 'w').write(s)
    print('jit: %s parks for a snapshot' % p.split('/')[-1])
edit(d + '/safepointMechanism.inline.hpp', [
("""// Caller is responsible for using a memory barrier if needed.
inline void SafepointMechanism::ThreadData::set_polling_page(""", """// A snapshot is being taken (snap/snap.c; not linked into a build without snapshots).
extern "C" int snap_asked(void) __attribute__((weak));
inline bool snapshot_asked() { return snap_asked != nullptr && snap_asked() != 0; }

// Caller is responsible for using a memory barrier if needed.
inline void SafepointMechanism::ThreadData::set_polling_page("""),
("  return global_poll() || thread->handshake_state()->has_operation() JFR_ONLY(", "  return global_poll() || snapshot_asked() || thread->handshake_state()->has_operation() JFR_ONLY("),
("  if (global_poll() || // Safepoint\n", "  if (global_poll() || // Safepoint\n      snapshot_asked() ||\n"),
])
edit(d + '/safepointMechanism.cpp', [
('#include "runtime/stackWatermarkSet.hpp"\n', '#include "runtime/stackWatermarkSet.hpp"\n#include "runtime/threadSMR.inline.hpp"\n'),
("""  JFR_ONLY(Jfr::check_and_process_sample_request(thread);)
  update_poll_values(thread);
""", """  JFR_ONLY(Jfr::check_and_process_sample_request(thread);)
  if (snapshot_asked()) {  // a wait that does not wait: it parks there (__wrap_emscripten_futex_wait, snap.c)
    static volatile int never = 0;
    emscripten_futex_wait(&never, 1, 0);
  }
  update_poll_values(thread);
"""),
("""void SafepointMechanism::initialize_header(""", """extern "C" void jvm_snapshot_asked(void) {
  Thread* self = Thread::current_or_null();
  if (self == nullptr) return;
  for (JavaThreadIteratorWithHandle jtiwh; JavaThread* t = jtiwh.next(); )
    if (t != self) SafepointMechanism::arm_local_poll_release(t);
}

void SafepointMechanism::initialize_header("""),
])
p = d + '/safepointMechanism.cpp'; s = open(p).read()
if 'emscripten/threading.h' not in s: open(p, 'w').write(s.replace('#include "runtime/threadSMR.inline.hpp"\n', '#include "runtime/threadSMR.inline.hpp"\n#include <emscripten/threading.h>\n'))
EOF3
# The interpreter's frame in one pass, as jit_enter's: a store for each word, no stack pointer in memory between.
# Without room, and for a synchronized or native method, as before. (No barrier: aot_enter_k.)
python3 - "$Z/zeroInterpreter_zero.cpp" <<'EOF3'
import sys
p = sys.argv[1]; s = open(p).read()
if 'jit_frames' in s:
    print('jit: the interpreter builds its frame in one pass already'); sys.exit(0)
a = """  ZeroStack *stack = thread->zero_stack();

  // Calculate the size of the frame we'll build, including
"""
assert s.count(a) == 1
s = s.replace(a, """  ZeroStack *stack = thread->zero_stack();

  if (jit_frames && !method->is_native() && !method->is_synchronized()) {  // -Djit.frames=false: as below
    ConstMethod* cm = method->constMethod();
    ConstantPool* constants = cm->constants();
    int words = cm->max_stack() + Method::extra_stack_entries(), max_locals = cm->max_locals();
    int extra = max_locals - cm->size_of_parameters();
    if (stack->available_words() >= extra + header_words + words && stack->abi_stack_available(thread) >= 0) {
      intptr_t* sp = stack->sp();
      for (int i = extra; i > 0; i--) *--sp = 0;
      intptr_t* locals = sp + (max_locals - 1);
      *--sp = 0;  // next_frame, filled in later
      intptr_t* fp = sp;
      *--sp = INTERPRETER_FRAME;
      sp -= header_words - 2;
      interpreterState istate = (interpreterState) sp;
      istate->set_locals(locals);
      istate->set_method(method);
      istate->set_mirror(*constants->pool_holder()->java_mirror_handle().ptr_raw());
      istate->set_self_link(istate);
      istate->set_prev_link(nullptr);
      istate->set_thread(thread);
      istate->set_bcp(cm->code_base());
      istate->set_constants(constants->cache());
      istate->set_msg(BytecodeInterpreter::method_entry);
      istate->set_oop_temp(nullptr);
      istate->set_callee(nullptr);
      istate->set_monitor_base((BasicObjectLock*) sp);
      istate->set_stack_base(sp);
      istate->set_stack(sp - 1);
      sp -= words;
      istate->set_stack_limit(sp - 1);
      stack->set_sp(sp);
      return (InterpreterFrame *) fp;
    }
  }

  // Calculate the size of the frame we'll build, including
""")
open(p, 'w').write(s)
print('jit: the interpreter builds its frame in one pass')
EOF3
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
s = s.replace(a, a + ' -sALLOW_TABLE_GROWTH --js-library $S/jit/jit_install.js $S/build/jit/bytecode_jit.o $S/build/jit/jit_module.o')
open(p, 'w').write(s)
print('jit: build.sh links jit/jit_install.js with a growable table')
EOF
