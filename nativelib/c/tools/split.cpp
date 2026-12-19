// split: cut a large rebased module (tools/rebias.cpp) into parts that a compiler can hold in memory.
//
// Every part gets a share of the lifted functions. The functions whose blocks are in the tables of indirect jumps go
// with those tables, in part 0, as do the variables and the embedded ELF. The instructions' semantics and small
// constants (without block addresses) are copied into each part, so that they are still inlined. What parts share is named with PREFIX,
// because several libraries are linked into one wasm.
//
// usage: split in.bc OUT PREFIX PARTS   ->  OUT.0.bc ... OUT.<PARTS-1>.bc
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/Utils/Cloning.h>

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

using namespace llvm;

static bool holds_block(const Constant *c) {
  if (isa<BlockAddress>(c)) return true;
  return !isa<GlobalValue>(c) && any_of(c->operands(), [](const Use &u) { return holds_block(cast<Constant>(u)); });
}

int main(int argc, char **argv) {
  if (argc != 5) {
    fprintf(stderr, "usage: split in.bc OUT PREFIX PARTS\n");
    return 2;
  }
  std::string out = argv[2], prefix = std::string(argv[3]) + "_";
  int parts = atoi(argv[4]);
  LLVMContext ctx;
  SMDiagnostic err;
  auto m = parseIRFile(argv[1], err, ctx);
  if (!m || parts < 1) {
    err.print(argv[0], errs());
    return 1;
  }
  auto *table = m->getNamedGlobal(prefix + "ecv_fun_ptrs");
  auto *entries = table ? dyn_cast<ConstantArray>(table->getInitializer()) : nullptr;
  if (!entries) {
    fprintf(stderr, "split: no function table\n");
    return 1;
  }
  std::map<const GlobalValue *, int> part;  // what exists once; everything else is copied
  size_t total = 0, first = 0;
  auto lifted = [&](Function *f) {
    if (f->isDeclaration() || part.count(f)) return;
    bool in_tables = any_of(f->users(), [](User *u) { return isa<BlockAddress>(u); });
    part[f] = in_tables ? 0 : -1;
    total += f->getInstructionCount();
    if (in_tables) first += f->getInstructionCount();
  };
  for (auto &e : entries->operands())
    if (auto *f = dyn_cast<Function>(e->stripPointerCasts())) {
      lifted(f);
      for (auto *kind : {".body", ".switch"})  // what rebias wrapped
        if (auto *body = m->getFunction((f->getName() + kind).str())) lifted(body);
    }
  for (auto &g : m->globals())
    if (!g.isDeclaration() && !g.getName().starts_with("llvm.") &&
        (!g.isConstant() || g.hasExternalLinkage() || holds_block(g.getInitializer()) || m->getDataLayout().getTypeAllocSize(g.getValueType()) > 4096))
      part[&g] = 0;
  // In the module's order, so that neighbours stay together.
  size_t share = total / parts + 1, size = first;
  if (first >= share && parts > 1) share = (total - first) / (parts - 1) + 1;  // part 0 is full already
  int at = 0;
  for (auto &f : *m) {
    auto it = part.find(&f);
    if (it == part.end() || it->second == 0) continue;
    if (size >= share && at < parts - 1) at++, size = 0;
    it->second = at;
    size += f.getInstructionCount();
  }
  for (auto &[cgv, _] : part) {
    auto *gv = const_cast<GlobalValue *>(cgv);
    if (!gv->getName().starts_with(prefix)) gv->setName(prefix + "_" + gv->getName().str());
    gv->setLinkage(GlobalValue::ExternalLinkage);
    gv->setVisibility(GlobalValue::HiddenVisibility);
  }
  for (int i = 0; i < parts; i++) {
    ValueToValueMapTy map;
    auto p = CloneModule(*m, map, [&](const GlobalValue *gv) {
      auto it = part.find(gv);
      return it == part.end() || it->second == i;
    });
    std::error_code ec;
    raw_fd_ostream o(out + "." + std::to_string(i) + ".bc", ec, sys::fs::OF_None);
    WriteBitcodeToFile(*p, o);
  }
  fprintf(stderr, "split: %zu instructions, %zu of them with the jump tables, in %d parts\n", total, first, parts);
}
