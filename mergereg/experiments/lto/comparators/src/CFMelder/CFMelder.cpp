//===- Hello.cpp - Example code from "Writing an LLVM Pass" ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements two versions of the LLVM "Hello World" pass described
// in docs/WritingAnLLVMPass.html
//
//===----------------------------------------------------------------------===//
#include "llvm/Transforms/CFMelder/CFMelder.h"
#include "CFMelderUtils.h"
#include "RegionMelder.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/CGSCCPassManager.h"
#include "llvm/Analysis/DominanceFrontier.h"
#include "llvm/Analysis/DominanceFrontierImpl.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/PostDominators.h"
#include "llvm/Analysis/RegionInfo.h"
#include "llvm/Analysis/RegionInfoImpl.h"
#include "llvm/Analysis/TargetTransformInfo.h"
#include "llvm/Frontend/OpenMP/OMP.h.inc"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/IPO/FunctionMerging.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/Local.h"
#include <algorithm>
#include <cmath>
#include <set>
#include <sstream>
#include <string>

using namespace llvm;

#define DEBUG_TYPE "cfmelder"

static cl::opt<bool>
    ForceMerging("force-cf-merging", cl::init(false), cl::Hidden,
                 cl::desc("Always perform merging regardless of target"));

static cl::opt<bool>
    RunCFMelderAnalysisOnly("cfmelder-analysis-only", cl::init(false),
                            cl::Hidden,
                            cl::desc("Run control-melding analysis only"));
// static cl::opt<bool>
//     DisableRecursiveMelding("disable-recursive-melding", cl::init(false),
//     cl::Hidden,
//                  cl::desc("Disable recurisve melding"));

static cl::opt<std::string> RunCFMeldingOnlyOnFunction(
    "run-cfmelding-on-function", cl::init(""), cl::Hidden,
    cl::desc("Limit CFMelding for this function only"));

static cl::opt<bool> NoSimplifyCFGAfterMelding(
    "no-simplifycfg-after-melding", cl::init(false), cl::Hidden,
    cl::desc("Do not simplify the CFG after control-flow melding"));

static cl::opt<bool> RunMeldingOnce("run-cfmelding-once", cl::init(false),
                                    cl::Hidden,
                                    cl::desc("Perform one melding and exit"));

static cl::opt<unsigned>
    MaxIterations("cfmelding-max-iteration", cl::init(10), cl::Hidden,
                  cl::desc("Maximum number of iterations performed by CFMelder "
                           "on the whole function"));
static bool simplifyFunction(Function &F, TargetTransformInfo &TTI,
                             SimplifyCFGOptions &Options) {
  bool Changed = false;
  bool LocalChange = false;
  do {
    LocalChange = false;
    for (auto &BB : make_range(F.begin(), F.end())) {
      if (simplifyCFG(&BB, TTI, nullptr, Options)) {
        LocalChange = true;
        break;
      }
    }

    Changed |= LocalChange;

  } while (LocalChange);
  return Changed;
}

/*
static int computeCodeSize(Function *F, TargetTransformInfo &TTI) {
  float CodeSize = 0;
  for (Instruction &I : instructions(*F)) {
    switch(I.getOpcode()) {
    case Instruction::PHI:
      CodeSize += 0.2;
      break;
    default:
      CodeSize += TTI.getInstructionCost(
                       &I, TargetTransformInfo::TargetCostKind::TCK_CodeSize)
                    .getValue()
                    .getValue();
    }
  }
  return CodeSize;
}
*/

SmallVector<unsigned> llvm::runCFM(BasicBlock *BB, DominatorTree &DT,
                                   PostDominatorTree &PDT,
                                   TargetTransformInfo &TTI,
                                   SmallVector<unsigned> &OnIdxs) {
  bool LocalChange = false, AnyChange = false;
  SmallVector<unsigned> ProfitableIdxs;
  if (Utils::isValidMergeLocation(*BB, DT, PDT)) {
    Function *Func = BB->getParent();
    ControlFlowGraphInfo CFGInfo(*Func, DT, PDT, TTI);
    RegionAnalyzer RA(BB, CFGInfo);
    RA.computeRegionMatch();

    // if OnIdxs is non-empty apply melding to those indexes only
    SmallVector<unsigned> IdxsToProcess;
    if (!OnIdxs.empty()) {
      for (unsigned I : OnIdxs)
        IdxsToProcess.push_back(I);
    } else {
      for (unsigned I = 0; I < RA.regionMatchSize(); ++I)
        IdxsToProcess.push_back(I);
    }

    if (RA.hasAnyProfitableMatch()) {

      for (unsigned I : IdxsToProcess) {
        if (!RA.isRegionMatchProfitable(I))
          continue;

        int SizeBefore = EstimateFunctionSize(Func, TTI);
        RegionMelder RM(RA);
        RM.merge(I);
        int SizeAfter = EstimateFunctionSize(Func, TTI);

        if (SizeBefore > SizeAfter) {
          ProfitableIdxs.push_back(I);
        }
        LocalChange = true;
      }

      if (LocalChange) {
        DT.recalculate(*Func);
        PDT.recalculate(*Func);
        AnyChange = true;
        LocalChange = false;
      }
    }
  }

  // PP: What I really want is to return whether this call modified Func
  // Could pass-by-ref a bool for that but I am lazy so I add garbage to
  // ProfitableIdxs to make sure that it's always non-empty when Func was
  // modified
  if (AnyChange && ProfitableIdxs.size() == 0)
    ProfitableIdxs.push_back(UINT_MAX);
  return ProfitableIdxs;
}


#include "../../ReferenceSearch.h"

void llvm::mergereg_reference::branchCandidates(
    Function &F, DominatorTree &DT, PostDominatorTree &PDT,
    TargetTransformInfo &TTI,
    function_ref<void(ArrayRef<BasicBlock *>, ArrayRef<BasicBlock *>, bool)>
        Add) {
  std::optional<ControlFlowGraphInfo> CFGInfo;
  for (BasicBlock *Root : post_order(&F.getEntryBlock())) {
    if (!isa<CondBrInst>(Root->getTerminator()))
      continue;
    if (Utils::isValidMergeLocation(*Root, DT, PDT)) {
      if (!CFGInfo)
        CFGInfo.emplace(F, DT, PDT, TTI);
      RegionAnalyzer RA(Root, *CFGInfo);
      RA.computeRegionMatch();
      for (unsigned I = 0; I < RA.regionMatchSize(); ++I) {
        if (!RA.isRegionMatchProfitable(I))
          continue;
        auto [LeftEntry, RightEntry] = RA.getRegionMatchEntryBlocks(I);
        auto [LeftExit, RightExit] = RA.getRegionMatchExitBlocks(I);
        auto Mapping = RA.getRegionMatch(I);
        SmallPtrSet<BasicBlock *, 16> RightBlocks;
        for (auto &Entry : Mapping)
          RightBlocks.insert(Entry.second);
        SmallVector<BasicBlock *> Left{LeftEntry}, Right{RightEntry};
        for (BasicBlock &BB : F) {
          if (&BB != LeftEntry && &BB != LeftExit && Mapping.contains(&BB))
            Left.push_back(&BB);
          if (&BB != RightEntry && &BB != RightExit && RightBlocks.contains(&BB))
            Right.push_back(&BB);
        }
        Add(Left, Right, RA.requireRegionReplication());
      }
    }
    semeCandidate(*Root, DT,
                  [&](ArrayRef<BasicBlock *> Left, ArrayRef<BasicBlock *> Right) {
                    Add(Left, Right, false);
                  });
  }
}
