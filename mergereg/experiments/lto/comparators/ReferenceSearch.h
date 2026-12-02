// Read-only candidate selection shared with the MergeReg ablation.
#pragma once

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

namespace llvm {
class BasicBlock;
class DominatorTree;
class Function;
class Module;
class PostDominatorTree;
class TargetTransformInfo;

namespace mergereg_reference {
void wholeFunctions(Module &M,
                    function_ref<Function *(Function &, Function &)> Try);
void branchCandidates(
    Function &F, DominatorTree &DT, PostDominatorTree &PDT,
    TargetTransformInfo &TTI,
    function_ref<void(ArrayRef<BasicBlock *>, ArrayRef<BasicBlock *>, bool)>
        Add);
void semeCandidate(
    BasicBlock &Root, DominatorTree &DT,
    function_ref<void(ArrayRef<BasicBlock *>, ArrayRef<BasicBlock *>)> Add);
} // namespace mergereg_reference
} // namespace llvm
