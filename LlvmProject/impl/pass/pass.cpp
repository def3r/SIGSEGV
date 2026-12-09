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
#include <llvm/IR/InstrTypes.h>
#include <llvm/Support/raw_ostream.h>

// NOTE: CFG Available at
// Simplified: https://godbolt.org/z/r458o79EW
// Actual:     https://godbolt.org/z/Tvf71cG6b

using namespace llvm;

struct OuterLoop {
  BasicBlock::phi_iterator_impl<> itPartitionIt, itBestVal;
};

// Algorithm Recogonition ... or better, loop idiom recogonition.
// Data:
//   - vec<vec<int>> : a vec of partitions
//   - i32           : best maxcut val
//
// Data Flow:
// Control Flow:
//
// Constraints:
// 1. Nested loop with depth 1 (outer loop and inner loop)
// 2. Outer loop must iterate over the partitions vec
//    - best_val i32 must be updated in the outer loop latch
//    - because we canonicalize the loops:
//      - best_val will have a PHINode in outer loop header
//      - the iterator ptr to partition vec will have a PHINode in outer loop
//      header
// 3. iterator ptr PHINode must have `only`:
//    - 2 entries: from loop preheader and loop latch
//    - loop preheader: must init the iterator to vec::begin
//    - loop latch: must incr the current iterator by 1
//
// - The entire loop structure must not have any side-effect. (because we will
// be replacing the loops)

#define PASS_FAILED(msg)                                                       \
  errs() << "EXIT: " << msg << "\n";                                           \
  return PreservedAnalyses::all()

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
          PASS_FAILED("More than 2 phis in the loop, exiting match");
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
                PASS_FAILED("Val coming from preheader must be a const 0");
              }
            }
          }
          outerLoop.itBestVal = phi;
        } else if (ty->isPointerTy()) {
          // TODO: any checks for here?
          outerLoop.itPartitionIt = phi;
        } else {
          PASS_FAILED("Unknown ty for phi node: " << ty
                                                  << "; must be int or ptr");
        }

        errs() << "\n";
      }

      // NOTE: branch cond can be tricky, the comp can be on
      // vec.begin == vec.end or vec.begin != vec.end
      Instruction *terminator = bb->getTerminator();
      CondBrInst *br = dyn_cast<CondBrInst>(terminator);
      if (br == nullptr) {
        PASS_FAILED("EXIT: branch isntruction is not the terminator instr");
      }

      Value *cond = br->getCondition();
      unsigned numSucc = br->getNumSuccessors();
      // When will this be not 2?
      if (numSucc != 2) {
        PASS_FAILED("num of successors aren;t 2?");
      }
      BasicBlock *brTrue = br->getSuccessor(0), *brFalse = br->getSuccessor(1);

      Instruction *condInst = dyn_cast<Instruction>(cond);
      if (condInst == nullptr) {
        PASS_FAILED("cond not an instr?");
      }
      auto opcode = condInst->getOpcode();
      CmpInst::Predicate predicate = CmpInst::Predicate::BAD_ICMP_PREDICATE;
      if (opcode == Instruction::ICmp) {
        auto cmpInst = cast<CmpInst>(condInst);
        predicate = cmpInst->getPredicate();
        Value *op0 = cmpInst->getOperand(0), *op1 = cmpInst->getOperand(1);
        errs() << "Predicate: " << predicate << "\n";
        // Check that one of the operand is phi with ptr ty
        // TODO: Check that the other operand is vector::end?

        // FIXME: Is this the right way to compare llvm::Value* ?
        if (op0 != &(*outerLoop.itPartitionIt) and
            op1 != &(*outerLoop.itPartitionIt)) {
          PASS_FAILED("ICmp does not cmp a phi node");
        }
      }

      // NOTE: Assuming we are comparing vec_it with vec::end,
      // on branch cond true,
      // an eq  predicate should branch to for.end
      // an neq predicate should branch to nested for
      if (predicate == CmpInst::Predicate::BAD_ICMP_PREDICATE) {
        PASS_FAILED("BAD_ICMP_PREDICATE\n");
      }
      if (predicate == CmpInst::Predicate::ICMP_EQ) {
        errs() << "body: " << brFalse->getName() << "\n";
      } else if (predicate == CmpInst::Predicate::ICMP_NE) {
        errs() << "body: " << brTrue->getName() << "\n";
      } else {
        PASS_FAILED("Unhandled case for predicate " << predicate);
      }

      // NOTE: Outer loop for.body allocates the subset over partition
      // TODO: Do we check for allocations? (if they are of the correct ty?)

      // Outer Loop Latch:
      loop->getLoopLatch()->dump();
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
