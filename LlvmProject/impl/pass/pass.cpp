#include "llvm/IR/Analysis.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Plugins/PassPlugin.h"

#include "llvm/Analysis/LoopInfo.h"

#include "llvm/Transforms/IPO/AlwaysInliner.h"
#include "llvm/Transforms/InstCombine/InstCombine.h"
#include "llvm/Transforms/Scalar.h"
#include "llvm/Transforms/Scalar/IndVarSimplify.h"
#include "llvm/Transforms/Scalar/LoopPassManager.h"
#include "llvm/Transforms/Scalar/SROA.h"
#include "llvm/Transforms/Scalar/SimplifyCFG.h"
#include "llvm/Transforms/Utils/LCSSA.h"
#include "llvm/Transforms/Utils/LoopSimplify.h"
#include "llvm/Transforms/Utils/Mem2Reg.h"
#include <llvm/IR/DerivedTypes.h>
#include <llvm/Support/raw_ostream.h>

// NOTE: CFG Available at
// Simplified: https://godbolt.org/z/r458o79EW
// Actual:     https://godbolt.org/z/Tzrs1f9GG

using namespace llvm;

struct OuterLoop {
  BasicBlock::phi_iterator_impl<> itPartitionIt, itBestVal;
};

namespace {
struct TempPass : public RequiredPassInfoMixin<TempPass> {
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &AM) {
    const StringRef Fname = F.getName();
    if (Fname.find("maxcut_brute") == std::string::npos) {
      return PreservedAnalyses::all();
    }

    OuterLoop outerLoop;
    LoopInfo &LInfo = AM.getResult<LoopAnalysis>(F);

    for (Loop *loop : LInfo.getTopLevelLoops()) {
      errs() << loop->getName() << " " << loop->getLoopDepth() << "\n";
      auto subLoops = loop->getSubLoops();
      if (subLoops.size() != 0) {
        errs() << "Subloop size: " << subLoops.size() << "\n";
      }

      // NOTE: for outer loop
      // Must contain [ONLY] 2 PHI nodes
      // Must contain terminator instr as branch
      // The condition must be an operation on vector PHINode
      // TODO: Can [ONLY] be dropped?

      BasicBlock *bb = loop->getHeader();
      auto it_range = bb->phis();
      SmallVector<BasicBlock::phi_iterator_impl<>, 2> phis{};
      for (auto phi_it = it_range.begin(); phi_it != it_range.end(); phi_it++) {
        if (phis.size() == 2) {
          errs() << "More than 2 phis in the loop, exiting match\n";
          return PreservedAnalyses::all();
        }
        phis.push_back(phi_it);
      }

      // NOTE: [ONLY] Two Phis
      // 1. i32
      // 2. ptr
      // TODO: do we check pointee ty?
      for (auto phi : phis) {
        PHINode &p = *phi;
        unsigned int numIncVals = p.getNumIncomingValues();
        Type *ty = p.getType();

        // TODO: Only Allow numIncVals == 2

        errs() << "Processing PHI: " << p.getName() << "\n";
        errs() << "No of inc vals: " << numIncVals << "\n";
        errs() << "PHI Ty        : " << *ty << "\n";

        // TODO: Do we need to check if one edge is from pre-header of loop and
        // the other is from the latch? Or is that implied somehow?

        if (ty == IntegerType::getInt32Ty(F.getContext())) {
          // The preheader edge should initialize to 0
          // TODO: Do we also check the edge coming from for.end(?)
          for (unsigned int i = 0; i < numIncVals; i++) {
            BasicBlock *bb = p.getIncomingBlock(i);
            Value *val = p.getIncomingValue(i);
            if (bb == loop->getLoopPreheader()) {
              errs() << "Preheader block val: " << *val << "\n";
              ConstantInt *CI = dyn_cast<ConstantInt>(val);
              if (CI == nullptr || not CI->isZero()) {
                errs() << "EXIT: Val coming from preheader must be a const 0\n";
                return PreservedAnalyses::all();
              }
            }
          }
          outerLoop.itBestVal = phi;
        } else if (ty->isPointerTy()) {
          // TODO: any checks for here?
          outerLoop.itPartitionIt = phi;
        } else {
          errs() << "EXIT: Unknown ty for phi node: " << ty
                 << "; must be int or ptr\n";
          return PreservedAnalyses::all();
        }

        errs() << "\n";
      }

      // NOTE: branch cond can be tricky, the comp can be on
      // vec.begin == vec.end or vec.begin != vec.end
      Instruction *terminator = bb->getTerminator();
      CondBrInst *br = dyn_cast<CondBrInst>(terminator);
      if (br == nullptr) {
        errs() << "EXIT: branch isntruction is not the terminator instr\n";
      }

      Value *cond = br->getCondition();
      unsigned numSucc = br->getNumSuccessors();
      // When will this be not 2?
      if (numSucc != 2) {
        errs() << "EXIT: num of successors aren;t 2?";
        return PreservedAnalyses::all();
      }

      Instruction *condInst = dyn_cast<Instruction>(cond);
      if (condInst == nullptr) {
        errs() << "EXIT: cond not an instr?";
        return PreservedAnalyses::all();
      }
      condInst->dump();
    }

    return PreservedAnalyses::all();
  }
};
} // namespace

void registerTempPass(PassBuilder &PB) { // NOLINT
  PB.registerPipelineStartEPCallback(
      [](ModulePassManager &MPM, OptimizationLevel OptLevel) -> void {
        FunctionPassManager FPM;
        FPM.addPass(SROAPass(SROAOptions())); // sroa
        FPM.addPass(PromotePass());           // mem2reg
        FPM.addPass(LoopSimplifyPass());      // loop-simplify
        FPM.addPass(LCSSAPass());             // lcssa

        FPM.addPass(
            createFunctionToLoopPassAdaptor(IndVarSimplifyPass())); // indvars

        FPM.addPass(SimplifyCFGPass()); // simplifycfg
        FPM.addPass(InstCombinePass(InstCombineOptions().setVerifyFixpoint(
            false)));                   // instcombine<no-verify-fixpoint>
        FPM.addPass(SimplifyCFGPass()); // simplifycfg
        FPM.addPass(InstCombinePass()); // instcombine
        FPM.addPass(TempPass());

        MPM.addPass(AlwaysInlinerPass()); // always-inliner
        MPM.addPass(createModuleToFunctionPassAdaptor(std::move(FPM)));
      });
}

extern "C" ::llvm::PassPluginLibraryInfo LLVM_ATTRIBUTE_WEAK
llvmGetPassPluginInfo() {
  return {LLVM_PLUGIN_API_VERSION, "temp", LLVM_VERSION_STRING,
          [](PassBuilder &PB) { registerTempPass(PB); }};
}
