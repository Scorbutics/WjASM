// Part of jit_zero.cpp (included there, once): the machine's memory order, for the VM's barriers
// (orderAccess_linux_zero.hpp, as jit/install-hotspot.sh changes it) and the compiled code's after an allocation.
//
// wasm does not say what it runs on, and a snapshot taken on one machine is restored on another: so this is asked in
// each process, not compiled in. The question: the sign of 0/0, which wasm leaves to the machine. x86 makes its
// default NaN negative; ARM, RISC-V, LoongArch, POWER and s390 make it positive. An engine that computes it by
// itself (a constant folded, an interpreter written in C++ on ARM) answers positive or as its machine does. Positive
// means weakly ordered: the fence. An x86 program translated for ARM (Rosetta) runs with x86's order.
extern "C" { int wjasm_weak_memory = 1; }
__thread int wjasm_barrier_word = 0;
extern "C" int jit_weak_forced(int was);  // jit/jit_install.js: a test
extern "C" EMSCRIPTEN_KEEPALIVE int* jit_order_addr() { return &wjasm_weak_memory; }  // snap.js
static bool jit_order = true;  // -Djit.order=false: always the fence

// Once when the VM starts (jit_settings, at the first linked class: fences until then), and in a restored process by
// every thread before it resumes (jit_restore_thread): snap.js has put 1 back before it starts any. They all get
// the same answer.
static NOINLINE void jit_ask_machine() {
  volatile float zero = 0;
  float nan = zero / zero;
  uint32_t bits;
  memcpy(&bits, &nan, 4);
  int weak = jit_order && (bits >> 31) == 1 && !jit_weak_forced(wjasm_weak_memory) ? 0 : 1;
  if (wjasm_weak_memory != weak) wjasm_weak_memory = weak;
}
