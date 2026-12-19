/*
 * The JIT tier for Zero on wasm (WjASM docs/jit.md): methods compiled to wasm at run time, installed in
 * the function table of every thread, entered through jit_entry like AOT code through its ZeroEntry.
 * Installed into cpu/zero by WjASM's jit/install-hotspot.sh.
 */
#ifndef CPU_ZERO_JIT_ZERO_HPP
#define CPU_ZERO_JIT_ZERO_HPP

#include "memory/allStatic.hpp"
#include "utilities/globalDefinitions.hpp"

class Method;

class Jit : AllStatic {
 public:
  // The entry for a method being linked, or null: it stays interpreted. -Djit=true turns the tier on;
  // -Djit.only=<prefix>: only methods of classes whose internal name starts with it;
  // -Djit.log=true: each method compiled and each one left, with the reason.
  static address entry_for(Method* m);
};

#endif
