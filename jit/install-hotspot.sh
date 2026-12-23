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
static const int jit_backedges = 64;
bool jit_hot(Method* m, address pc);
void jit_osr(interpreterState istate, JavaThread* thread);
// The class of the receivers the interpreter meets at each virtual and interface call (jit_receivers.inline.hpp), by the
// bytecode's address: a table of one size, a call's place in it lost to another's now and then. null: not recorded.
struct JitReceiver { address pc; Klass* klass; int hits, others; };
static const int jit_receiver_bits = 12;
extern JitReceiver* jit_receivers;
void jit_receiver_other(JitReceiver* r, address pc, Klass* k);
inline JitReceiver* jit_receiver_at(address pc) {
  return &jit_receivers[(uint32_t) (uintptr_t) pc * 2654435761u >> (32 - jit_receiver_bits)];
}
inline void jit_receiver(address pc, Klass* k) {
  if (jit_receivers == nullptr) return;
  JitReceiver* r = jit_receiver_at(pc);
  if (r->pc == pc && r->klass == k) r->hits++;
  else jit_receiver_other(r, pc, k);
}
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
edit(share + '/interpreter/zero/bytecodeInterpreter.cpp', 'jit_receiver', [
("""              callee = (Method*) rcvrKlass->method_at_vtable(entry->table_index());
            }
          } else {
""", """              jit_receiver(pc, rcvrKlass);
              callee = (Method*) rcvrKlass->method_at_vtable(entry->table_index());
            }
          } else {
"""),
("""        InstanceKlass* int2 = (InstanceKlass*) rcvr->klass();

        // Receiver subtype check""", """        InstanceKlass* int2 = (InstanceKlass*) rcvr->klass();
        jit_receiver(pc, int2);

        // Receiver subtype check"""),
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
# A method handle's linkToVirtual and linkToInterface pop their MemberName, then may throw (a null receiver, no such
# method). The exception's allocation may collect, and a collection finds the caller's arguments by the call's
# signature from the top of its stack: without the MemberName, one word off, an int taken for a reference.
# And linkToSpecial looks at its receiver, as other CPUs' does: a final or private method was run with a null this.
python3 - "$Z/methodHandles_zero.cpp" <<'EOF4'
import sys
p = sys.argv[1]; s = open(p).read()
if 'wjasm_unpop' in s:
    print('jit: method handles already throw with their arguments in place'); sys.exit(0)
def rep(a, b, n):
    global s
    assert s.count(a) == n, (n, a)
    s = s.replace(a, b)
rep('void MethodHandles::throw_AME(', '''// popFromStack undone: nothing has run since, so the popped word is still there.
static void wjasm_unpop(interpreterState istate) { istate->set_stack(istate->stack() - 1); }

void MethodHandles::throw_AME(''', 1)
i = s.index('int MethodHandles::method_handle_entry_linkToInterface(')
head, s = s[:i], s[i:]
rep('    throw_NPE(THREAD);', '    wjasm_unpop(istate);\n    throw_NPE(THREAD);', 2)  # linkToInterface, linkToVirtual
rep('    throw_AME(recv->klass(), target, THREAD);', '    wjasm_unpop(istate);\n    throw_AME(recv->klass(), target, THREAD);', 1)
s = head + s
rep("""  oop vmentry = popFromStack(THREAD);

  Method* vmtarget = (Method*) java_lang_invoke_MemberName::vmtarget(vmentry);

  invoke_target(vmtarget, THREAD);
""", """  oop vmentry = popFromStack(THREAD);

  Method* vmtarget = (Method*) java_lang_invoke_MemberName::vmtarget(vmentry);

  if (method->intrinsic_id() == vmIntrinsics::_linkToSpecial) {
    InterpreterFrame *frame = THREAD->top_zero_frame()->as_interpreter_frame();
    interpreterState istate = frame->interpreter_state();
    intptr_t* topOfStack = istate->stack();
    int numArgs = vmtarget->size_of_parameters();
    oop recv = STACK_OBJECT(-numArgs);
    if (recv == nullptr) {
      wjasm_unpop(istate);
      throw_NPE(THREAD);
      return 0;
    }
  }

  invoke_target(vmtarget, THREAD);
""", 1)
open(p, 'w').write(s)
print('jit: method handles throw with their arguments in place')
EOF4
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
# Direct calls (docs/jit.md): every entry says how compiled code calls it (ZeroEntry: a function of the table and the
# modules a thread must have for it; any callee through jit_stub); the frame's layout is the JIT's to know; a
# finished method's result goes where its first argument was, whatever lies between its locals and its frame; and
# the interface cache forgets unloaded classes.
python3 - "$S/deps/jdksrc/src/hotspot" <<'EOF4'
import sys
def patch(p, mark, reps):
    p = sys.argv[1] + '/' + p; s = open(p).read()
    if mark in s: print('jit: %s already patched' % p.rsplit('/', 1)[1]); return
    for a, b in reps:
        assert s.count(a) == 1, (p, a)
        s = s.replace(a, b)
    open(p, 'w').write(s)
    print('jit: %s patched' % p.rsplit('/', 1)[1])
patch('cpu/zero/entry_zero.hpp', 'jit_stub', [
('class ZeroEntry {\n', 'extern "C" jlong jit_stub(JavaThread*, intptr_t*, volatile uintptr_t*, Method*, int*);  // jit_zero.cpp\n\nclass ZeroEntry {\n'),
('  address _entry_point;\n', '  address _entry_point;\n  int _function;  // what compiled code calls: an index in the function table,\n  int _modules;   // once the thread has this many of the JIT\'s modules\n'),
('    _entry_point = entry_point;\n', '    _entry_point = entry_point;\n    _function = (int) (intptr_t) &jit_stub;\n    _modules = 0;\n'),
('  static ByteSize entry_point_offset() {', '  void set_compiled(int function, int modules) { _function = function; _modules = modules; }\n  static ByteSize function_offset() { return byte_offset_of(ZeroEntry, _function); }\n  int function() const { return _function; }\n  int modules() const { return _modules; }\n  static ByteSize modules_offset() { return byte_offset_of(ZeroEntry, _modules); }\n  static ByteSize entry_point_offset() {'),
])
patch('cpu/zero/bytecodeInterpreter_zero.hpp', 'JitLayout', [
(' private:\n  interpreterState _self_link;\n', ' friend struct JitLayout;  // jit_zero.cpp\n private:\n  interpreterState _self_link;\n'),
])
patch('cpu/zero/bytecodeInterpreter_zero.hpp', 'An AotFrame, in its order', [
(' private:\n  interpreterState _self_link;\n', ''' private:
  // An AotFrame, in its order (jit_zero.cpp's JitFrame starts here): what compiled code needs of a frame it builds
  // is this, and not a copy. _prev_link, which only debug printing reads, is then the ZeroStack.
  JavaThread*           _thread;        // the vm's java thread pointer
  interpreterState      _prev_link;     // previous interpreter state
  interpreterState      _self_link;
  Method*               _method;        // method being executed
  intptr_t*             _locals;        // local variable pointer
  frame_manager_message _result;        // result to frame manager
'''),
])
patch('share/interpreter/zero/bytecodeInterpreter.hpp', 'the others are in', [
('    JavaThread*           _thread;        // the vm\'s java thread pointer\n', '    // Some fields; the others are in bytecodeInterpreter_zero.hpp.\n'),
('    intptr_t*             _locals;        // local variable pointer\n', ''),
('    Method*               _method;        // method being executed\n', ''),
('    frame_manager_message _result;        // result to frame manager\n', ''),
('    interpreterState      _prev_link;     // previous interpreter state\n', ''),
])
patch('cpu/zero/zeroInterpreter_zero.cpp', 'whatever lies between', [
('''  // Unwind the current frame
  thread->pop_zero_frame();

  // Pop our local variables
  stack->set_sp(stack->sp() + method->max_locals());
''', '''  // Unwind the current frame
  thread->pop_zero_frame();

  // Pop our local variables, whatever lies between them and the frame (a compiled method's JitFrame)
  stack->set_sp(istate->locals() + 1);
'''),
])
patch('share/classfile/systemDictionary.cpp', 'jit_classes_unloaded', [
('bool SystemDictionary::do_unloading(GCTimer* gc_timer) {\n', '#ifdef __EMSCRIPTEN__\nvoid jit_classes_unloaded();  // cpu/zero/jit_zero.cpp\n#endif\nbool SystemDictionary::do_unloading(GCTimer* gc_timer) {\n'),
('  if (unloading_occurred) {\n    SymbolTable::trigger_cleanup();\n', '  if (unloading_occurred) {\n#ifdef __EMSCRIPTEN__\n    jit_classes_unloaded();\n#endif\n    SymbolTable::trigger_cleanup();\n'),
])
EOF4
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
