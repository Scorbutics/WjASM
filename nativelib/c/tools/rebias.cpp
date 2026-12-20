// rebias: make an elfconv-lifted library module loadable at an address chosen at run time.
//
// The library was rebased (nativelib/c/rebase.py) to LINK, a high 64-bit address that no other value in
// the program carries, then lifted. Every 64-bit constant in [LINK, LINK+SPAN) in the lifted code is an
// image address (a PC, an ADRP page, a return address); it becomes (c - LINK) + <PREFIX>_base, loaded at
// run time. Tables keep link addresses: the runtime subtracts the bias when it looks them up.
//
// The tables are renamed with PREFIX, the rebased ELF is embedded as <PREFIX>_elf (the runtime maps its
// PT_LOAD segments and applies its relocations), and everything else is internalized so several lifted
// libraries can be linked into one wasm.
//
// With an eh file (nativelib/c/eh.py), the functions that can be re-entered are wrapped for the runtime's
// ecv_guard, and the unwinder's "load all registers and go" function ends in ecv_resume.
// One that may change to another stack runs inside ecv_same_stack.
//
// A lifted function whose entry is inside a data object of an executable section (STT_OBJECT: assembly keeps
// tables among its code, as OpenSSL's P-256 points) is data read as code: its body becomes a trap.
// ECV_COVERAGE=1: each lifted function counts its calls, in <PREFIX>_ecv_cov (u64, in the order of the function
// table), which the runtime prints (rt/modules.inc).
//
// usage: rebias in.bc out.bc PREFIX LINK SPAN elf [eh]
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Format.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using namespace llvm;

int main(int argc, char **argv) {
  if (argc != 7 && argc != 8) {
    fprintf(stderr, "usage: rebias in.bc out.bc PREFIX LINK SPAN elf [eh]\n");
    return 2;
  }
  std::string prefix = argv[3];
  uint64_t link = strtoull(argv[4], nullptr, 0), span = strtoull(argv[5], nullptr, 0);
  // ADRP's operand is the page plus the instruction's own offset in its page: up to the end of the last page.
  span = (span + 0xfff) & ~0xfffULL;
  LLVMContext ctx;
  SMDiagnostic err;
  auto m = parseIRFile(argv[1], err, ctx);
  if (!m) {
    err.print(argv[0], errs());
    return 1;
  }
  auto *i64 = Type::getInt64Ty(ctx);
  auto *base = new GlobalVariable(*m, i64, false, GlobalValue::ExternalLinkage,
                                  ConstantInt::get(i64, 0), prefix + "_base");
  auto in_image = [&](Value *v) -> ConstantInt * {
    auto *c = dyn_cast<ConstantInt>(v);
    if (c && c->getBitWidth() == 64 && c->getZExtValue() - link < span) return c;
    return nullptr;
  };

  // The instructions the lifter left to the runtime's interpreter, for translate_app.py to check.
  if (auto *warning = m->getFunction("__ecv_warning")) {
    std::error_code ec;
    raw_fd_ostream list(std::string(argv[2]) + ".untranslated", ec);
    for (auto *u : warning->users())
      if (auto *c = dyn_cast<CallInst>(u); c && c->arg_size() == 4)
        if (auto *pc = dyn_cast<ConstantInt>(c->getArgOperand(2))) list << format_hex(pc->getZExtValue(), 0) << "\n";
  }

  // The function tables: link address -> lifted function, in table order.
  std::vector<std::pair<uint64_t, Function *>> table;
  {
    auto *vmas = m->getNamedGlobal("_ecv_fun_vmas"), *ptrs = m->getNamedGlobal("_ecv_fun_ptrs");
    auto *va = vmas ? dyn_cast<ConstantDataArray>(vmas->getInitializer()) : nullptr;
    auto *pa = ptrs ? dyn_cast<ConstantArray>(ptrs->getInitializer()) : nullptr;
    if (!va || !pa) {
      fprintf(stderr, "rebias: the function tables are not plain arrays\n");
      return 1;
    }
    for (unsigned i = 0; i < va->getNumElements() && i < pa->getNumOperands(); i++)
      table.push_back({va->getElementAsInteger(i), dyn_cast<Function>(pa->getOperand(i)->stripPointerCasts())});
  }

  // Data objects in executable sections, from the ELF's symbol tables.
  std::vector<std::pair<uint64_t, uint64_t>> objects;
  {
    auto file = MemoryBuffer::getFile(argv[6]);
    if (!file) {
      fprintf(stderr, "rebias: cannot read %s\n", argv[6]);
      return 1;
    }
    const auto *e = (const uint8_t *) (*file)->getBufferStart();
    const size_t size = (*file)->getBufferSize();
    auto u16 = [&](size_t at) { uint16_t v; memcpy(&v, e + at, 2); return v; };
    auto u32 = [&](size_t at) { uint32_t v; memcpy(&v, e + at, 4); return v; };
    auto u64 = [&](size_t at) { uint64_t v; memcpy(&v, e + at, 8); return v; };
    const uint64_t shoff = u64(40);
    const unsigned shnum = u16(60);
    auto sh = [&](unsigned i) { return shoff + 64 * (size_t) i; };
    for (unsigned i = 0; shoff + 64 * (size_t) shnum <= size && i < shnum; i++) {
      const uint32_t type = u32(sh(i) + 4);
      if (type != 2 && type != 11) continue;  // SHT_SYMTAB, SHT_DYNSYM
      const uint64_t off = u64(sh(i) + 24), len = u64(sh(i) + 32);
      for (uint64_t at = off; at + 24 <= off + len && at + 24 <= size; at += 24) {
        const uint8_t info = e[at + 4];
        const uint16_t shndx = u16(at + 6);
        const uint64_t value = u64(at + 8), n = u64(at + 16);
        if ((info & 15) != 1 || !n || shndx == 0 || shndx >= shnum) continue;  // STT_OBJECT, defined, sized
        if (u64(sh(shndx) + 8) & 4) objects.push_back({value, value + n});        // SHF_EXECINSTR
      }
    }
  }
  size_t trapped = 0;
  for (auto &entry : table) {
    const uint64_t vma = entry.first;
    Function *f = entry.second;
    if (!f || f->isDeclaration() || none_of(objects, [&](auto &r) { return vma >= r.first && vma < r.second; })) continue;
    // (Block addresses into it become 1; nothing jumps there.)
    f->deleteBody();
    IRBuilder<> b(BasicBlock::Create(ctx, "data", f));
    b.CreateIntrinsic(Intrinsic::trap, {}, {});
    b.CreateUnreachable();
    trapped++;
  }
  fprintf(stderr, "rebias: %zu data objects in code, %zu lifted functions there made traps\n", objects.size(), trapped);

  if (getenv("ECV_COVERAGE") && *getenv("ECV_COVERAGE") == '1') {
    auto *at = ArrayType::get(i64, table.size());
    auto *cov = new GlobalVariable(*m, at, false, GlobalValue::ExternalLinkage, ConstantAggregateZero::get(at),
                                   prefix + "_ecv_cov");
    for (size_t i = 0; i < table.size(); i++) {
      Function *f = table[i].second;
      if (!f || f->isDeclaration()) continue;
      IRBuilder<> b(&*f->getEntryBlock().getFirstInsertionPt());
      auto *slot = b.CreateConstInBoundsGEP2_64(at, cov, 0, i);
      b.CreateStore(b.CreateAdd(b.CreateLoad(i64, slot), ConstantInt::get(i64, 1)), slot);
    }
    fprintf(stderr, "rebias: %zu functions count their calls\n", table.size());
  }

  size_t biased = 0, odd = 0;
  for (auto &f : *m) {
    if (f.isDeclaration()) continue;
    std::vector<std::pair<Instruction *, unsigned>> uses;
    for (auto &bb : f)
      for (auto &inst : bb)
        for (unsigned i = 0; i < inst.getNumOperands(); i++) {
          auto *op = inst.getOperand(i);
          if (in_image(op)) uses.push_back({&inst, i});
          else if (auto *ce = dyn_cast<ConstantExpr>(op))
            for (auto &u : ce->operands())
              if (in_image(u)) odd++;
        }
    for (auto [inst, i] : uses) {
      auto *c = cast<ConstantInt>(inst->getOperand(i));
      Instruction *at = inst;
      if (auto *phi = dyn_cast<PHINode>(inst)) at = phi->getIncomingBlock(i)->getTerminator();
      if (isa<SwitchInst>(inst) && i > 0) {
        odd++;  // a switch case value cannot be a run-time value
        continue;
      }
      IRBuilder<> b(at);
      auto *v = b.CreateAdd(b.CreateLoad(i64, base), ConstantInt::get(i64, c->getZExtValue() - link));
      inst->setOperand(i, v);
      biased++;
    }
  }

  // remill's annotations are calls: a flag or comparison "computation" returns its first argument
  // (variadic: on wasm each call builds its arguments in memory), function_return does nothing, barriers
  // are fences. Fold them into plain IR.
  size_t folded = 0;
  for (auto &f : *m) {
    if (!f.isDeclaration()) continue;
    auto n = f.getName();
    bool value = n.starts_with("__remill_flag_computation_") || n.starts_with("__remill_compare_");
    bool noop = n == "__remill_function_return" || n == "__remill_mark_as_used";
    bool fence = n.starts_with("__remill_barrier_");
    if (!value && !noop && !fence) continue;
    std::vector<CallInst *> calls;
    for (auto *u : f.users())
      if (auto *c = dyn_cast<CallInst>(u))
        if (c->getCalledFunction() == &f) calls.push_back(c);
    for (auto *c : calls) {
      if (value) c->replaceAllUsesWith(c->getArgOperand(0));
      else if (fence) new FenceInst(ctx, AtomicOrdering::SequentiallyConsistent, SyncScope::System, c);
      else if (!c->use_empty()) continue;
      c->eraseFromParent();
      folded++;
    }
  }
  fprintf(stderr, "rebias: %zu remill annotation calls folded\n", folded);

  if (argc == 8) {
    // The functions by link address: the lifter's two parallel tables.
    std::map<uint64_t, Function *> by_vma;
    auto *vmas = m->getNamedGlobal("_ecv_fun_vmas"), *ptrs = m->getNamedGlobal("_ecv_fun_ptrs");
    auto *va = vmas ? dyn_cast<ConstantDataArray>(vmas->getInitializer()) : nullptr;
    auto *pa = ptrs ? dyn_cast<ConstantArray>(ptrs->getInitializer()) : nullptr;
    if (!va || !pa) {
      fprintf(stderr, "rebias: the function tables are not plain arrays\n");
      return 1;
    }
    for (unsigned i = 0; i < va->getNumElements() && i < pa->getNumOperands(); i++)
      if (auto *f = dyn_cast<Function>(pa->getOperand(i)->stripPointerCasts())) by_vma[va->getElementAsInteger(i)] = f;
    std::ifstream in(argv[7]);
    std::string kind, addr;
    size_t guarded = 0, restores = 0;
    if (!in) {
      fprintf(stderr, "rebias: cannot read %s\n", argv[7]);
      return 1;
    }
    while (in >> kind >> addr) {
      if (kind != "guard" && kind != "restore" && kind != "switch") continue;
      auto it = by_vma.find(strtoull(addr.c_str(), nullptr, 0));
      if (it == by_vma.end() || it->second->isDeclaration()) {
        fprintf(stderr, "rebias: %s %s: not a lifted function\n", kind.c_str(), addr.c_str());
        return 1;
      }
      Function *body = it->second;
      // The lifter's entry dispatch (TraceLifter.cpp), without which it would restart from its beginning.
      if (kind == "guard" && none_of(*body, [](BasicBlock &bb) {
            return bb.getName().starts_with("L_no_reentry") || bb.getName().starts_with("L_near_jump");
          })) {
        fprintf(stderr, "rebias: %s %s: lifted without an entry dispatch\n", kind.c_str(), addr.c_str());
        return 1;
      }
      auto *ft = body->getFunctionType();
      auto *ptr = PointerType::get(ctx, 0);
      auto name = body->getName().str();
      body->setName(name + (kind == "switch" ? ".switch" : ".body"));
      auto *w = Function::Create(ft, GlobalValue::ExternalLinkage, name, *m);
      // Everything but the body's own block addresses now means the wrapper.
      body->replaceUsesWithIf(w, [](Use &u) { return !isa<BlockAddress>(u.getUser()); });
      it->second = w;
      IRBuilder<> b(BasicBlock::Create(ctx, "", w));
      std::vector<Value *> args;
      for (auto &a : w->args()) args.push_back(&a);
      if (kind == "switch") {
        auto g = m->getOrInsertFunction(
            "ecv_same_stack", FunctionType::get(b.getVoidTy(), {ptr, args[0]->getType(), args[1]->getType(),
                                                               args[2]->getType(), args[3]->getType()}, false));
        b.CreateCall(g, {body, args[0], args[1], args[2], args[3]});
      } else if (kind == "guard") {
        auto g = m->getOrInsertFunction(
            "ecv_guard", FunctionType::get(b.getVoidTy(), {ptr, args[0]->getType(), args[1]->getType(),
                                                          args[2]->getType(), args[3]->getType()}, false));
        b.CreateCall(g, {body, args[0], args[1], args[2], args[3]});
        guarded++;
      } else {
        b.CreateCall(ft, body, args);
        b.CreateCall(m->getOrInsertFunction("ecv_resume", FunctionType::get(b.getVoidTy(), {args[1]->getType()}, false)),
                     {args[1]});
        restores++;
      }
      b.CreateRetVoid();
    }
    fprintf(stderr, "rebias: %zu functions guarded, %zu register restores\n", guarded, restores);
  }

  // Embed the rebased ELF.
  auto buf = MemoryBuffer::getFile(argv[6]);
  if (!buf) {
    fprintf(stderr, "rebias: cannot read %s\n", argv[6]);
    return 1;
  }
  auto *data = ConstantDataArray::getRaw((*buf)->getBuffer(), (*buf)->getBufferSize(),
                                         Type::getInt8Ty(ctx));
  auto *elf = new GlobalVariable(*m, data->getType(), true, GlobalValue::ExternalLinkage, data,
                                 prefix + "_elf");
  elf->setAlignment(Align(16));
  new GlobalVariable(*m, i64, true, GlobalValue::ExternalLinkage,
                     ConstantInt::get(i64, (*buf)->getBufferSize()), prefix + "_elf_size");
  new GlobalVariable(*m, i64, true, GlobalValue::ExternalLinkage, ConstantInt::get(i64, link),
                     prefix + "_link");

  const char *tables[] = {"_ecv_fun_vmas",
                          "_ecv_fun_ptrs",
                          "_ecv_block_address_array_size",
                          "_ecv_block_address_ptrs_array",
                          "_ecv_block_address_vmas_array",
                          "_ecv_block_address_size_array",
                          "_ecv_block_address_fn_vma_array"};
  for (auto *t : tables) {
    auto *g = m->getNamedGlobal(t);
    if (!g) {
      fprintf(stderr, "rebias: missing %s\n", t);
      return 1;
    }
    g->setName(prefix + t);
  }
  // llvm.used / llvm.compiler.used pin every semantics function and ISEL table of the remill runtime
  // bitcode: drop them, so only what the lifted code reaches is kept.
  for (auto *n : {"llvm.used", "llvm.compiler.used"})
    if (auto *g = m->getNamedGlobal(n)) g->eraseFromParent();
  if (auto *f = m->getFunction("__remill_intrinsics")) f->eraseFromParent();
  std::string keep = prefix + "_";
  for (auto &g : m->global_values()) {
    if (g.isDeclaration() || g.getName().starts_with(keep) || g.getName().starts_with("llvm.")) continue;
    g.setLinkage(GlobalValue::InternalLinkage);
    g.setVisibility(GlobalValue::DefaultVisibility);
  }
  // The lifter labelled the module aarch64; the compiler that builds it picks the real target.
  m->setTargetTriple("");
  m->setDataLayout("");
  std::error_code ec;
  raw_fd_ostream out(argv[2], ec, sys::fs::OF_None);
  WriteBitcodeToFile(*m, out);
  fprintf(stderr, "rebias: %zu constants biased, %zu left (in constant expressions or switches)\n",
          biased, odd);
  return odd ? 1 : 0;
}
