// pieces: a rebased library (tools/rebias.cpp) as the bitcode of a loadable module (module.sh), in parts that a compiler
// can hold in memory, like tools/split.cpp; and, given the functions that run (a profile), in two modules: the main one,
// loaded with the library, and a cold one, loaded when one of its functions is first called (rt/modules.inc).
//
// - The embedded ELF is left out (<PREFIX>_elf is 16 zero bytes): stamp.py records how the rebased image differs from the
//   .so beside the module, and the loader makes it again from that .so.
// - The main module has the profile's functions, those whose blocks are in the tables of indirect jumps or that another
//   constant names, the variables and the tables. Its <PREFIX>_ecv_fun_ptrs has a null pointer for each cold function.
// - The cold module has the rest, and <PREFIX>_ecv_cold_vmas (0 at the end) and <PREFIX>_ecv_cold_ptrs, which the loader
//   puts in the place of those null pointers. It uses the main module's variables (imported: GOT.mem).
// - A direct call from one module into the other becomes a call to __remill_function_call, the runtime's dispatch: it
//   takes the same arguments, the callee's address among them.
// The instructions' semantics and small constants are copied into each part, as split does.
//
// usage: pieces in.bc OUT PREFIX PARTS [HOT]  ->  OUT.main.0.bc ..., OUT.cold.0.bc ... (with HOT); prints "MAIN COLD"
//   HOT: the offsets from the library's start (hexadecimal, one a line or separated by spaces) of the functions that ran.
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
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace llvm;

static bool holds_block(const Constant *c) {
  if (isa<BlockAddress>(c)) return true;
  return !isa<GlobalValue>(c) && any_of(c->operands(), [](const Use &u) { return holds_block(cast<Constant>(u)); });
}

[[noreturn]] static void fail(const std::string &why) {
  fprintf(stderr, "pieces: %s\n", why.c_str());
  exit(1);
}

int main(int argc, char **argv) {
  if (argc != 5 && argc != 6) {
    fprintf(stderr, "usage: pieces in.bc OUT PREFIX PARTS [HOT]\n");
    return 2;
  }
  const std::string out = argv[2], prefix = std::string(argv[3]) + "_";
  const int parts = atoi(argv[4]);
  const bool split_cold = argc == 6;
  LLVMContext ctx;
  SMDiagnostic err;
  auto m = parseIRFile(argv[1], err, ctx);
  if (!m || parts < 1) {
    err.print(argv[0], errs());
    return 1;
  }
  auto *i64 = Type::getInt64Ty(ctx);
  auto *ptr = PointerType::get(ctx, 0);

  // The ELF, out.
  if (auto *elf = m->getNamedGlobal(prefix + "elf")) {
    auto *ty = ArrayType::get(Type::getInt8Ty(ctx), 16);
    auto *empty = new GlobalVariable(*m, ty, true, elf->getLinkage(), ConstantAggregateZero::get(ty), "", elf);
    empty->setAlignment(Align(16));
    empty->takeName(elf);
    elf->replaceAllUsesWith(empty);
    elf->eraseFromParent();
  } else {
    fail("no " + prefix + "elf");
  }

  auto *table = m->getNamedGlobal(prefix + "ecv_fun_ptrs");
  auto *vmas_g = m->getNamedGlobal(prefix + "ecv_fun_vmas");
  auto *link_g = m->getNamedGlobal(prefix + "link");
  auto *entries = table ? dyn_cast<ConstantArray>(table->getInitializer()) : nullptr;
  auto *vmas = vmas_g ? dyn_cast<ConstantDataArray>(vmas_g->getInitializer()) : nullptr;
  if (!entries || !vmas || !link_g) fail("no function table");
  const uint64_t link = cast<ConstantInt>(link_g->getInitializer())->getZExtValue();

  std::set<uint64_t> hot;
  if (split_cold) {
    std::ifstream in(argv[5]);
    if (!in) fail(std::string("cannot read ") + argv[5]);
    std::string w;
    while (in >> w) hot.insert(link + std::stoull(w, nullptr, 16));
  }

  // Each lifted function with what rebias wrapped of it: the piece (0 main, 1 cold) of the group.
  std::map<Function *, Function *> head;  // member -> the function in the table
  std::map<Function *, uint64_t> vma_of;  // the function in the table -> its address
  std::map<Function *, int> piece;
  std::vector<Function *> order;  // the table's
  size_t main_insts = 0, cold_insts = 0;
  for (unsigned i = 0; i < entries->getNumOperands(); i++) {
    auto *f = dyn_cast<Function>(entries->getOperand(i)->stripPointerCasts());
    if (!f || f->isDeclaration() || head.count(f)) continue;
    std::vector<Function *> group{f};
    for (auto *kind : {".body", ".switch"})
      if (auto *b = m->getFunction((f->getName() + kind).str())) group.push_back(b);
    bool in_tables = false;
    size_t insts = 0;
    for (auto *g : group) {
      // In the jump tables, or named by another constant (the lifter's entry): main.
      in_tables |= any_of(g->users(), [&](User *u) { return isa<BlockAddress>(u) || (isa<Constant>(u) && u != entries); });
      insts += g->getInstructionCount();
      head[g] = f;
    }
    const uint64_t vma = vmas->getElementAsInteger(i);
    vma_of[f] = vma;
    const int p = split_cold && !in_tables && !hot.count(vma) ? 1 : 0;
    piece[f] = p;
    (p ? cold_insts : main_insts) += insts;
    order.push_back(f);
  }
  const auto piece_of = [&](Function *f) { return piece.at(head.at(f)); };

  // Calls from one module into the other: through the runtime.
  size_t crossing = 0;
  if (split_cold) {
    auto *dispatch = m->getFunction("__remill_function_call");
    if (!dispatch) fail("no __remill_function_call");
    for (auto &[member, f] : head) {
      for (auto &bb : *member)
        for (auto &inst : bb) {
          auto *call = dyn_cast<CallInst>(&inst);
          auto *callee = call ? call->getCalledFunction() : nullptr;
          if (!callee || !head.count(callee) || piece_of(callee) == piece_of(member)) continue;
          if (head.at(callee) != callee)
            fail("a call into the middle of " + head.at(callee)->getName().str() + " from the other module");
          if (call->getFunctionType() != dispatch->getFunctionType())
            fail("a call to " + callee->getName().str() + " is not like __remill_function_call");
          call->setCalledFunction(dispatch);
          crossing++;
        }
    }
    // Anything else that names a function of the other module.
    for (auto &[member, f] : head)
      for (auto *u : member->users()) {
        if (auto *i = dyn_cast<Instruction>(u)) {
          if (piece_of(i->getFunction()) != piece_of(member) && head.count(i->getFunction()))
            fail(i->getFunction()->getName().str() + " names " + member->getName().str() + ", in the other module");
        } else if (!isa<BlockAddress>(u) && u != entries && piece_of(member)) {
          fail("a constant names " + member->getName().str() + ", a cold function");
        }
      }

    // The main table: null for the cold functions. The cold ones' own table.
    std::vector<Constant *> ptrs, cold_ptrs;
    std::vector<uint64_t> cold_vmas;
    for (unsigned i = 0; i < entries->getNumOperands(); i++) {
      Constant *e = entries->getOperand(i);
      auto *f = dyn_cast<Function>(e->stripPointerCasts());
      if (f && piece.count(f) && piece[f]) {
        ptrs.push_back(ConstantPointerNull::get(ptr));
        cold_ptrs.push_back(e);
        cold_vmas.push_back(vmas->getElementAsInteger(i));
      } else {
        ptrs.push_back(e);
      }
    }
    table->setInitializer(ConstantArray::get(entries->getType(), ptrs));
    cold_vmas.push_back(0);
    auto *cv = ConstantDataArray::get(ctx, cold_vmas);
    new GlobalVariable(*m, cv->getType(), true, GlobalValue::ExternalLinkage, cv, prefix + "ecv_cold_vmas");
    auto *cpt = ArrayType::get(ptr, cold_ptrs.size());
    new GlobalVariable(*m, cpt, true, GlobalValue::ExternalLinkage, ConstantArray::get(cpt, cold_ptrs), prefix + "ecv_cold_ptrs");
  }

  // Parts: each module's share of the parts, by size.
  const size_t total = main_insts + cold_insts;
  int main_parts = std::max(1, (int) ((double) parts * main_insts / total + 0.5)), cold_parts = 0;
  if (cold_insts) cold_parts = std::max(1, parts - main_parts), main_parts = std::min(main_parts, std::max(1, parts - 1));
  std::map<const GlobalValue *, int> part;  // what exists once, by part (cold ones after the main ones)
  for (auto &g : m->globals())
    if (!g.isDeclaration() && !g.getName().starts_with("llvm.") &&
        (!g.isConstant() || g.hasExternalLinkage() || holds_block(g.getInitializer()) ||
         m->getDataLayout().getTypeAllocSize(g.getValueType()) > 4096))
      part[&g] = g.getName() == prefix + "ecv_cold_vmas" || g.getName() == prefix + "ecv_cold_ptrs" ? main_parts : 0;
  for (int p = 0; p < 2; p++) {
    const int first = p ? main_parts : 0, count = p ? cold_parts : main_parts;
    if (!count) continue;
    size_t share = (p ? cold_insts : main_insts) / count + 1, size = 0;
    int at = first;
    for (auto &f : *m) {  // in the module's order, so that neighbours stay together
      if (!head.count(&f) || piece_of(&f) != p) continue;
      const bool fixed = any_of(f.users(), [](User *u) { return isa<BlockAddress>(u); });
      if (fixed && !p) {
        part[&f] = 0;
        continue;
      }
      if (size >= share && at < first + count - 1) at++, size = 0;
      part[&f] = at;
      size += f.getInstructionCount();
    }
  }
  // What a part shares with the others: hidden, but the variables a cold module takes from the main one.
  for (auto &[cgv, _] : part) {
    auto *gv = const_cast<GlobalValue *>(cgv);
    if (!gv->getName().starts_with(prefix)) gv->setName(prefix + "_" + gv->getName().str());
    gv->setLinkage(GlobalValue::ExternalLinkage);
    gv->setVisibility(split_cold && isa<GlobalVariable>(gv) ? GlobalValue::DefaultVisibility : GlobalValue::HiddenVisibility);
  }
  for (int i = 0; i < main_parts + cold_parts; i++) {
    ValueToValueMapTy map;
    auto p = CloneModule(*m, map, [&](const GlobalValue *gv) {
      auto it = part.find(gv);
      return it == part.end() || it->second == i;
    });
    std::error_code ec;
    const std::string name = i < main_parts ? out + ".main." + std::to_string(i) : out + ".cold." + std::to_string(i - main_parts);
    raw_fd_ostream o(name + ".bc", ec, sys::fs::OF_None);
    if (ec) fail("cannot write " + name + ".bc");
    WriteBitcodeToFile(*p, o);
  }
  fprintf(stderr, "pieces: %zu functions, %zu instructions; cold: %zu instructions, %zu calls between the modules\n",
          order.size(), total, cold_insts, crossing);
  printf("%d %d\n", main_parts, cold_parts);
}
