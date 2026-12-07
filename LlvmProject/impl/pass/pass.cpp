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

// CFG:
// Simplified: https://godbolt.org/z/r458o79EW
// Actual:     https://godbolt.org/z/Tzrs1f9GG

using namespace llvm;

namespace {
struct TempPass : public RequiredPassInfoMixin<TempPass> {
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &AM) {
    const StringRef Fname = F.getName();
    if (Fname.find("maxcut_brute") == std::string::npos) {
      return PreservedAnalyses::all();
    }

    LoopInfo &LInfo = AM.getResult<LoopAnalysis>(F);

    for (Loop *loop : LInfo.getTopLevelLoops()) {
      errs() << loop->getName() << " " << loop->getLoopDepth() << "\n";
      auto subLoops = loop->getSubLoops();
      if (subLoops.size() != 0) {
        errs() << "Subloop size: " << subLoops.size() << "\n";
      }
      // Must contain 2 PHI nodes
      BasicBlock* bb = loop->getHeader();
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
