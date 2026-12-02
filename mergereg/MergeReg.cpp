#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Analysis/AssumptionCache.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/PostDominators.h"
#include "llvm/Analysis/TargetTransformInfo.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/DebugInfo.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/GetElementPtrTypeIterator.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/ModuleSlotTracker.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Passes/PassBuilder.h"
#ifdef MERGEREG_LTO_PLUGIN
#include "llvm/Plugins/PassPlugin.h"
#include <chrono>
#include <cstdlib>
#endif
#ifdef MERGEREG_HAVE_REFERENCE_SEARCH
#include "experiments/lto/comparators/ReferenceSearch.h"
#endif
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Transforms/InstCombine/InstCombine.h"
#include "llvm/Transforms/Scalar/Reg2Mem.h"
#include "llvm/Transforms/Scalar/SimplifyCFG.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/CodeExtractor.h"
#include "llvm/Transforms/Utils/FunctionComparator.h"
#include "llvm/Transforms/Utils/Mem2Reg.h"
#include "llvm/Transforms/Utils/PromoteMemToReg.h"
#include "llvm/Transforms/Utils/ValueMapper.h"
#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace llvm;

#ifdef MERGEREG_LTO_PLUGIN
constexpr bool UseLTOLowering = true;
#else
constexpr bool UseLTOLowering = false;
#endif

namespace {
enum class AlignmentKind { LCS, RunAware, Positional };

#ifndef MERGEREG_LTO_PLUGIN
cl::opt<std::string> Input(cl::Positional, cl::Required,
                           cl::desc("<input IR>"));
cl::opt<std::string> Output("o", cl::init("-"), cl::desc("Output LLVM IR"));
cl::opt<std::string> Left("left",
                          cl::desc("Left region: function[:block,block,...]"));
cl::opt<std::string>
    Right("right",
          cl::desc("Right region: function[:block,block,...]"));
cl::opt<bool> Force("force",
                    cl::desc("Allow merges without an estimated saving"));
cl::opt<std::string>
    SizeTarget("size-target",
               cl::desc("LLVM target triple for object code-size comparison"));
cl::opt<AlignmentKind> Alignment(
    "alignment", cl::init(AlignmentKind::LCS),
    cl::desc("Instruction alignment inside candidate basic blocks"),
    cl::values(clEnumValN(AlignmentKind::LCS, "lcs",
                          "Longest common subsequence"),
               clEnumValN(AlignmentKind::RunAware, "run-aware",
                          "Global alignment with a charge for opening a run"),
               clEnumValN(AlignmentKind::Positional, "positional",
                          "Match instructions at the same offset")));
cl::opt<bool>
    MergeStats("merge-stats",
               cl::desc("Report block-pair, candidate IR, and size estimates"));
cl::opt<bool> ShareLoopLatch(
    "share-loop-latch",
    cl::desc(
        "Share loop-carried values and the latch in eligible block pairs"));
#else
constexpr AlignmentKind Alignment = AlignmentKind::LCS;
constexpr bool Force = false;
constexpr bool MergeStats = false;
constexpr bool ShareLoopLatch = true;
#endif

void reportStats(json::Object Stats) {
  errs() << "mergereg-stats: " << json::Value(std::move(Stats)) << '\n';
}

Error failure(const Twine &Message) {
  return createStringError(inconvertibleErrorCode(), Message);
}

struct Region {
  Function *Parent;
  SmallVector<BasicBlock *> Blocks;

  bool isWhole() const { return Blocks.empty(); }
};

Expected<Region> resolve(Module &M, StringRef Spec) {
  auto [Name, List] = Spec.split(':');
  Function *F = M.getFunction(Name);
  if (!F || F->isDeclaration())
    return failure("expected a defined function in '" + Spec + "'");

  Region R{F, {}};
  if (!Spec.contains(':'))
    return R;

  SmallVector<StringRef> Names;
  List.split(Names, ',', -1, true);
  ModuleSlotTracker Slots(&M);
  Slots.incorporateFunction(*F);
  for (StringRef BlockName : Names) {
    auto It = llvm::find_if(*F, [&](BasicBlock &BB) {
      if (BB.hasName())
        return BB.getName() == BlockName;
      unsigned Number;
      return !BlockName.getAsInteger(10, Number) &&
             Slots.getLocalSlot(&BB) == static_cast<int64_t>(Number);
    });
    if (It == F->end() || llvm::is_contained(R.Blocks, &*It))
      return failure("unknown or repeated block '" + BlockName + "' in '" +
                     Spec + "'");
    R.Blocks.push_back(&*It);
  }
  if (R.Blocks.empty())
    return failure("a region must specify at least one block");

  SmallPtrSet<BasicBlock *, 16> Selected(R.Blocks.begin(), R.Blocks.end());
  SmallPtrSet<BasicBlock *, 16> Reached;
  SmallVector<BasicBlock *> Worklist{R.Blocks.front()};
  DominatorTree DT(*F);
  while (!Worklist.empty()) {
    BasicBlock *BB = Worklist.pop_back_val();
    if (!Reached.insert(BB).second)
      continue;
    for (BasicBlock *Succ : successors(BB))
      if (Selected.contains(Succ))
        Worklist.push_back(Succ);
    for (BasicBlock *Pred : predecessors(BB))
      if (Selected.contains(Pred))
        Worklist.push_back(Pred);
  }

  for (BasicBlock *BB : R.Blocks) {
    if (!Reached.contains(BB) || !DT.isReachableFromEntry(BB))
      return failure("region blocks must be connected and reachable");
  }
  return R;
}

bool supportedType(Type *Ty) {
  return Ty->isSized() && (Ty->isFirstClassType() && !Ty->isTargetExtTy() &&
                           !Ty->containsNonLocalTargetExtType());
}

bool isShareableIntrinsic(Intrinsic::ID ID) {
  switch (ID) {
  case Intrinsic::smin:
  case Intrinsic::smax:
  case Intrinsic::umin:
  case Intrinsic::umax:
  case Intrinsic::fma:
  case Intrinsic::fmuladd:
  case Intrinsic::ctlz:
  case Intrinsic::cttz:
  case Intrinsic::fshl:
  case Intrinsic::fshr:
    return true;
  default:
    return false;
  }
}

bool supportedCall(const CallInst &CI) {
  const Function *Callee = CI.getCalledFunction();
  if (Callee && Callee->isIntrinsic() &&
      !isShareableIntrinsic(Callee->getIntrinsicID()))
    return isa<LifetimeIntrinsic, MemIntrinsic>(CI);
  for (unsigned I = 0; I < CI.arg_size(); ++I)
    if (CI.paramHasAttr(I, Attribute::InAlloca) ||
        CI.paramHasAttr(I, Attribute::Preallocated) ||
        CI.paramHasAttr(I, Attribute::SwiftError))
      return false;
  return !CI.isInlineAsm() && !CI.hasOperandBundles() && !CI.isMustTailCall() &&
         !CI.isConvergent() && !CI.cannotDuplicate() &&
         !CI.hasFnAttr(Attribute::ReturnsTwice) &&
         !CI.hasFnAttr(Attribute::NoMerge);
}

bool supportedInstruction(const Instruction &I, bool AllowAlloca) {
  if (!I.getType()->isVoidTy() && !supportedType(I.getType()))
    return false;
  if (I.isTerminator())
    return isa<CondBrInst, UncondBrInst, SwitchInst, ReturnInst,
               UnreachableInst>(I);
  if (UseLTOLowering && isa<NoAliasScopeDeclInst>(I))
    return AllowAlloca;
  if (auto *CI = dyn_cast<CallInst>(&I))
    return supportedCall(*CI);
  if (auto *AI = dyn_cast<AllocaInst>(&I))
    return AllowAlloca && !AI->isUsedWithInAlloca() && !AI->isSwiftError();
  return !isa<VAArgInst>(I);
}

bool supportedFunction(const Function &F, bool Whole = true) {
  // Full LTO may mark internal functions fastcc. Replacing their bodies
  // preserves their entry-point ABI and uses the helper's own convention.
  const auto CC = F.getCallingConv();
  const bool SupportedCC = CC == CallingConv::C ||
                           (CC == CallingConv::Fast && F.hasLocalLinkage());
  if (F.isVarArg() || !SupportedCC || F.hasGC() ||
      F.hasPersonalityFn() || F.hasPrefixData() || F.hasPrologueData() ||
      F.hasSection() ||
      F.getAddressSpace() !=
          F.getParent()->getDataLayout().getProgramAddressSpace())
    return false;

  // Preserve a narrow set of ABI-independent parameter contracts. Arguments
  // such as byval, sret and swifterror need a separate ABI lowering.
  for (const Argument &A : F.args()) {
    if (!supportedType(A.getType()))
      return false;
    for (Attribute Attr : F.getAttributes().getParamAttrs(A.getArgNo())) {
      if (Attr.isStringAttribute())
        return false;
      switch (Attr.getKindAsEnum()) {
      case Attribute::Alignment:
      case Attribute::Captures:
      case Attribute::Dereferenceable:
      case Attribute::DereferenceableOrNull:
      case Attribute::NoAlias:
      case Attribute::NoFree:
      case Attribute::NoUndef:
      case Attribute::NonNull:
      case Attribute::Range:
      case Attribute::ReadNone:
      case Attribute::ReadOnly:
      case Attribute::WriteOnly:
        break;
      case Attribute::DeadOnReturn:
      case Attribute::DeadOnUnwind:
      case Attribute::Initializes:
      case Attribute::Writable:
        // Region merging leaves these memory contracts on the original
        // function boundary. Whole-function merging can erase that boundary.
        if (Whole)
          return false;
        break;
      default:
        return false;
      }
    }
  }
  if (!F.getReturnType()->isVoidTy() && !supportedType(F.getReturnType()))
    return false;

  // Function-scoped semantics and code-generation settings travel with the
  // helper only when both sides have the same attributes. Reject attributes
  // that are tied to the original frame, symbol or optimization pipeline.
  for (Attribute Attr : F.getAttributes().getFnAttrs()) {
    if (Attr.isStringAttribute()) {
      StringRef Kind = Attr.getKindAsString();
      if (Kind != "target-cpu" && Kind != "target-features" &&
          Kind != "tune-cpu" && Kind != "frame-pointer" &&
          Kind != "denormal-fp-math" && Kind != "denormal-fp-math-f32" &&
          Kind != "no-trapping-math" && Kind != "stack-protector-buffer-size" &&
          Kind != "min-legal-vector-width")
        return false;
      continue;
    }
    switch (Attr.getKindAsEnum()) {
    case Attribute::AlwaysInline:
    case Attribute::Cold:
    case Attribute::Hot:
    case Attribute::InlineHint:
    case Attribute::Memory:
    case Attribute::MinSize:
    case Attribute::MustProgress:
    case Attribute::NoCallback:
    case Attribute::NoFree:
    case Attribute::NoInline:
    case Attribute::NoRecurse:
    case Attribute::NoReturn:
    case Attribute::NoSync:
    case Attribute::NoUnwind:
    case Attribute::OptimizeForSize:
    case Attribute::Speculatable:
    case Attribute::StackProtect:
    case Attribute::StackProtectReq:
    case Attribute::StackProtectStrong:
    case Attribute::UWTable:
    case Attribute::WillReturn:
      break;
    default:
      return false;
    }
  }
  return true;
}

Error checkRegion(const Region &R) {
  if (!supportedFunction(*R.Parent, R.isWhole()))
    return failure("unsupported function attributes or ABI in @" +
                   R.Parent->getName());
  SmallVector<BasicBlock *> Check(R.Blocks);
  if (R.isWhole())
    for (BasicBlock &BB : *R.Parent)
      Check.push_back(&BB);

  for (BasicBlock *BB : Check) {
    if (BB->hasAddressTaken() || BB->isEHPad())
      return failure("address-taken blocks and exception pads are unsupported");
    for (Instruction &I : *BB)
      if (!supportedInstruction(I, R.isWhole()))
        return failure("unsupported instruction '" + Twine(I.getOpcodeName()) +
                       "' in @" + R.Parent->getName() + ":" + BB->getName());
  }
  return Error::success();
}

struct Body {
  Function *F;
  CallInst *Site = nullptr;
};

Expected<Body> normalize(const Region &R) {
  if (R.isWhole())
    return Body{R.Parent};
  SmallPtrSet<BasicBlock *, 16> Selected(R.Blocks.begin(), R.Blocks.end());
  SmallPtrSet<BasicBlock *, 16> Exits;
  size_t Returns = 0;
  for (BasicBlock *BB : R.Blocks) {
    Returns += isa<ReturnInst>(BB->getTerminator());
    for (BasicBlock *Succ : successors(BB))
      if (!Selected.contains(Succ))
        Exits.insert(Succ);
  }
  if (Exits.size() + Returns >= 0xffff)
    return failure("the region exceeds LLVM's extraction exit limit");

  DominatorTree DT(*R.Parent);
  AssumptionCache AC(*R.Parent);
  CodeExtractor Extractor(R.Blocks, &DT, false, nullptr, nullptr, &AC);
  if (!Extractor.isEligible())
    return failure("LLVM rejected region extraction from @" +
                   R.Parent->getName());
  CodeExtractorAnalysisCache Cache(*R.Parent);
  Function *F = Extractor.extractCodeRegion(Cache);
  if (!F || !F->hasOneUse())
    return failure("could not extract region from @" + R.Parent->getName());
  auto *Site = dyn_cast<CallInst>(*F->user_begin());
  if (!Site)
    return failure("region extraction did not produce a direct call");
  // The extractor can synthesize instructions as part of the boundary ABI.
  if (Error Err = checkRegion(Region{F, {}}))
    return std::move(Err);
  return Body{F, Site};
}

bool canShare(const Instruction &A, const Instruction &B) {
  if (isa<PHINode, AllocaInst>(A) || A.isTerminator() ||
      A.getRawSubclassOptionalData() != B.getRawSubclassOptionalData() ||
      !A.isSameOperationAs(&B))
    return false;
  if (auto *Call = dyn_cast<CallInst>(&A)) {
    auto &Other = cast<CallInst>(B);
    const Function *Callee = Call->getCalledFunction();
    if (!Callee || Callee != Other.getCalledFunction() ||
        Call->getAttributes() != Other.getAttributes())
      return false;
    if (!Callee->isIntrinsic())
      return true;
    if (!isShareableIntrinsic(Callee->getIntrinsicID()))
      return false;
    for (unsigned I = 0; I < Call->arg_size(); ++I)
      if (Callee->hasParamAttribute(I, Attribute::ImmArg) &&
          Call->getArgOperand(I) != Other.getArgOperand(I))
        return false;
    return true;
  }
  if (auto *GEP = dyn_cast<GetElementPtrInst>(&A)) {
    auto &Other = cast<GetElementPtrInst>(B);
    if (GEP->getSourceElementType() != Other.getSourceElementType() ||
        GEP->getNoWrapFlags() != Other.getNoWrapFlags())
      return false;
    unsigned Index = 1;
    for (auto It = gep_type_begin(GEP), End = gep_type_end(GEP); It != End;
         ++It, ++Index)
      if (It.isStruct() && It.getOperand() != Other.getOperand(Index))
        return false;
  }
  return true;
}

struct Block {
  BasicBlock *Original;
  SmallVector<Instruction *> Code;
  SmallVector<std::pair<unsigned, unsigned>> OpcodeCounts;
};

Block describe(BasicBlock &BB) {
  Block B{&BB, {}, {}};
  DenseMap<unsigned, unsigned> Counts;
  for (Instruction &I : BB)
    // The shared body can select between distinct allocas, so omit
    // lifetime markers. The emitter drops alias-scope metadata along with
    // other non-debug metadata, so the scope declarations can be omitted.
    if (!isa<PHINode, DbgInfoIntrinsic>(I) && !I.isTerminator() &&
        !(UseLTOLowering && isa<LifetimeIntrinsic, NoAliasScopeDeclInst>(I))) {
      B.Code.push_back(&I);
      ++Counts[I.getOpcode()];
    }
  B.OpcodeCounts.append(Counts.begin(), Counts.end());
  llvm::sort(B.OpcodeCounts);
  return B;
}

SmallVector<Block> describe(Function &F) {
  SmallVector<Block> Blocks;
  for (BasicBlock &BB : F)
    Blocks.push_back(describe(BB));
  return Blocks;
}

struct Run {
  size_t Left;
  size_t Right;
  size_t Count;
};

SmallVector<Run> align(const Block &A, const Block &B) {
  const size_t N = A.Code.size(), M = B.Code.size();
  SmallVector<Run> Runs;
  auto Add = [&](size_t I, size_t J) {
    if (!Runs.empty() && Runs.back().Left + Runs.back().Count == I &&
        Runs.back().Right + Runs.back().Count == J) {
      ++Runs.back().Count;
    } else {
      Runs.push_back({I, J, 1});
    }
  };
  if (!N || !M)
    return Runs;

  // Use a bounded LCS for gaps, and HyFM-style positional matching on large
  // blocks. The cap bounds the working memory of each alignment.
  constexpr size_t MaxCells = 65536;
  if (N == M && llvm::all_of(llvm::seq<size_t>(0, N), [&](size_t I) {
        return canShare(*A.Code[I], *B.Code[I]);
      })) {
    return {{0, 0, N}};
  }
  if (Alignment == AlignmentKind::Positional || N + 1 > MaxCells / (M + 1)) {
    for (size_t I = 0; I < std::min(N, M); ++I)
      if (canShare(*A.Code[I], *B.Code[I]))
        Add(I, I);
    return Runs;
  }

  if (Alignment == AlignmentKind::RunAware) {
    // HyFM's global alignment with a +2 match and a -1 gap has a
    // four-point gain per match relative to leaving the two operations
    // private. Charge three points once per contiguous shared run for its
    // two incoming branches and one variant dispatch.
    constexpr int MatchGain = 4, RunCost = 3, Impossible = -1000000;
    struct Cell {
      int Best = 0;
      int Match = Impossible;
    };
    std::vector<Cell> Scores((N + 1) * (M + 1));
    auto At = [&](size_t I, size_t J) -> Cell & {
      return Scores[I * (M + 1) + J];
    };
    for (size_t I = N; I-- > 0;)
      for (size_t J = M; J-- > 0;) {
        Cell &Current = At(I, J);
        const Cell &Next = At(I + 1, J + 1);
        if (canShare(*A.Code[I], *B.Code[J]))
          Current.Match = MatchGain + std::max(Next.Match, Next.Best);
        Current.Best = std::max(
            {Current.Match - RunCost, At(I + 1, J).Best, At(I, J + 1).Best});
      }

    size_t I = 0, J = 0;
    bool Continuing = false;
    while (I < N && J < M) {
      const Cell &Current = At(I, J);
      if (Continuing || Current.Best == Current.Match - RunCost) {
        Add(I++, J++);
        Continuing = At(I, J).Match >= At(I, J).Best;
      } else if (At(I + 1, J).Best >= At(I, J + 1).Best) {
        ++I;
      } else {
        ++J;
      }
    }
    return Runs;
  }

  std::vector<unsigned> Scores((N + 1) * (M + 1));
  auto At = [&](size_t I, size_t J) -> unsigned & {
    return Scores[I * (M + 1) + J];
  };
  for (size_t I = N; I-- > 0;)
    for (size_t J = M; J-- > 0;)
      At(I, J) = canShare(*A.Code[I], *B.Code[J])
                     ? 1 + At(I + 1, J + 1)
                     : std::max(At(I + 1, J), At(I, J + 1));

  size_t I = 0, J = 0;
  while (I < N && J < M) {
    if (canShare(*A.Code[I], *B.Code[J])) {
      Add(I++, J++);
    } else if (At(I + 1, J) >= At(I, J + 1)) {
      ++I;
    } else {
      ++J;
    }
  }
  return Runs;
}

struct SelfLoop {
  CondBrInst *Branch;
  PHINode *Induction;
  BinaryOperator *Step;
  ICmpInst *Compare;
  unsigned Backedge;
  unsigned InductionOperand;
  unsigned StepOperand;
};

std::optional<SelfLoop> describeSelfLoop(const Block &B) {
  auto *Term = dyn_cast<CondBrInst>(B.Original->getTerminator());
  if (!Term || B.Code.size() < 2)
    return std::nullopt;
  const bool TrueBackedge = Term->getSuccessor(0) == B.Original;
  const bool FalseBackedge = Term->getSuccessor(1) == B.Original;
  // A single external incoming edge plus the self edge is required.
  if (TrueBackedge == FalseBackedge || pred_size(B.Original) != 2)
    return std::nullopt;
  auto *Compare = dyn_cast<ICmpInst>(B.Code.back());
  auto *Step = dyn_cast<BinaryOperator>(B.Code[B.Code.size() - 2]);
  if (!Compare || Compare != Term->getCondition() || !Step ||
      Step->getOpcode() != Instruction::Add ||
      (Compare->getOperand(0) != Step && Compare->getOperand(1) != Step))
    return std::nullopt;
  unsigned StepOperand = Compare->getOperand(0) == Step ? 0 : 1;
  if (auto *Bound = dyn_cast<Instruction>(Compare->getOperand(1 - StepOperand)))
    if (Bound->getParent() == B.Original)
      return std::nullopt;
  unsigned InductionOperand = isa<ConstantInt>(Step->getOperand(0)) ? 1 : 0;
  auto *Induction = dyn_cast<PHINode>(Step->getOperand(InductionOperand));
  if (!Induction || Induction->getParent() != B.Original ||
      Induction->getIncomingValueForBlock(B.Original) != Step ||
      !isa<ConstantInt>(Step->getOperand(1 - InductionOperand)))
    return std::nullopt;
  return SelfLoop{Term,
                  Induction,
                  Step,
                  Compare,
                  TrueBackedge ? 0u : 1u,
                  InductionOperand,
                  StepOperand};
}

using LoopPair = std::array<SelfLoop, 2>;

std::optional<LoopPair> compatibleLoopPair(const Block &A, const Block &B) {
  auto L = describeSelfLoop(A), R = describeSelfLoop(B);
  if (!L || !R || L->Backedge != R->Backedge ||
      L->InductionOperand != R->InductionOperand ||
      L->StepOperand != R->StepOperand || !canShare(*L->Step, *R->Step) ||
      !canShare(*L->Compare, *R->Compare) ||
      L->Step->getOperand(1 - L->InductionOperand) !=
          R->Step->getOperand(1 - R->InductionOperand))
    return std::nullopt;
  return LoopPair{*L, *R};
}

struct Pairing {
  size_t A;
  size_t B;
  SmallVector<Run> Runs;
  int64_t Score;
  std::optional<LoopPair> Loops;
};

unsigned opcodeOverlap(const Block &A, const Block &B) {
  auto I = A.OpcodeCounts.begin(), J = B.OpcodeCounts.begin();
  unsigned Overlap = 0;
  while (I != A.OpcodeCounts.end() && J != B.OpcodeCounts.end()) {
    if (I->first < J->first) {
      ++I;
    } else if (J->first < I->first) {
      ++J;
    } else {
      Overlap += std::min(I->second, J->second);
      ++I;
      ++J;
    }
  }
  return Overlap;
}

void retainLoopEntryRuns(ArrayRef<Block> A, ArrayRef<Block> B,
                         SmallVectorImpl<Pairing> &Pairs) {
  std::array<ArrayRef<Block>, 2> Blocks{A, B};
  std::array<DenseMap<BasicBlock *, size_t>, 2> Indices;
  std::array<SmallPtrSet<BasicBlock *, 16>, 2> Used;
  for (unsigned S = 0; S != 2; ++S)
    for (auto [Index, BB] : llvm::enumerate(Blocks[S]))
      Indices[S][BB.Original] = Index;
  for (const Pairing &Pair : Pairs) {
    Used[0].insert(A[Pair.A].Original);
    Used[1].insert(B[Pair.B].Original);
  }

  // Only extend a chosen latch pair along its corresponding preheaders and
  // optional entry guards. These are the setup blocks of the same rewrite.
  SmallVector<Pairing> Setup;
  for (const Pairing &Pair : Pairs) {
    if (!Pair.Loops)
      continue;
    std::array<BasicBlock *, 2> Next{A[Pair.A].Original, B[Pair.B].Original};
    SmallVector<Pairing, 2> Chain;
    for (unsigned Depth = 0; Depth != 2; ++Depth) {
      std::array<BasicBlock *, 2> Pred{
          Depth == 0
              ? *llvm::find_if(predecessors(Next[0]),
                               [&](BasicBlock *BB) { return BB != Next[0]; })
              : Next[0]->getSinglePredecessor(),
          Depth == 0
              ? *llvm::find_if(predecessors(Next[1]),
                               [&](BasicBlock *BB) { return BB != Next[1]; })
              : Next[1]->getSinglePredecessor()};
      if (!Pred[0] || !Pred[1] || Used[0].contains(Pred[0]) ||
          Used[1].contains(Pred[1]))
        break;
      const Instruction *L = Pred[0]->getTerminator();
      const Instruction *R = Pred[1]->getTerminator();
      auto IsExpectedBranch = [Depth](const Instruction *Term) {
        return Depth == 0 ? isa<UncondBrInst>(Term) : isa<CondBrInst>(Term);
      };
      if (!IsExpectedBranch(L) || !IsExpectedBranch(R) ||
          (L->getSuccessor(0) == Next[0]) != (R->getSuccessor(0) == Next[1]))
        break;
      size_t I = Indices[0].lookup(Pred[0]), J = Indices[1].lookup(Pred[1]);
      auto Runs = align(A[I], B[J]);
      if (!Runs.empty()) {
        Used[0].insert(Pred[0]);
        Used[1].insert(Pred[1]);
        Chain.push_back({I, J, std::move(Runs), 0, std::nullopt});
      }
      Next = Pred;
    }
    for (Pairing &Entry : llvm::reverse(Chain))
      Setup.push_back(std::move(Entry));
  }
  Pairs.append(std::make_move_iterator(Setup.begin()),
               std::make_move_iterator(Setup.end()));
}

SmallVector<Pairing> pairBlocks(ArrayRef<Block> A, ArrayRef<Block> B,
                                bool FuseMatchingCFG = UseLTOLowering) {
  SmallVector<Pairing> Result;
  SmallPtrSet<const BasicBlock *, 16> Used;
  SmallVector<size_t> Order;
  llvm::append_range(Order, llvm::seq<size_t>(0, A.size()));
  // Let longer blocks claim partners first. A single matching operation in
  // a short block should rarely exclude a larger run later in the function.
  llvm::stable_sort(Order, [&](size_t I, size_t J) {
    return A[I].Code.size() > A[J].Code.size();
  });
  for (size_t I : Order) {
    const Block &LeftBlock = A[I];
    Pairing Best{I, 0, {}, 0, std::nullopt};
    for (auto [J, RightBlock] : llvm::enumerate(B)) {
      if (Used.contains(RightBlock.Original))
        continue;

      auto Loops = ShareLoopLatch ? compatibleLoopPair(LeftBlock, RightBlock)
                                  : std::nullopt;
      // A shared latch can absorb short runs without the ordinary per-run
      // dispatch cost. Let the final size gate price the combined loop.
      const unsigned RunCharge =
          Force || Loops ? 0 : (FuseMatchingCFG ? 1 : 3);
      if (opcodeOverlap(LeftBlock, RightBlock) <= Best.Score + RunCharge)
        continue;
      auto Runs = align(LeftBlock, RightBlock);
      llvm::erase_if(Runs, [=](const Run &R) { return R.Count <= RunCharge; });
      int64_t Score = 0;
      for (const Run &R : Runs)
        Score += static_cast<int64_t>(R.Count) - RunCharge;
      if (Score > Best.Score)
        Best = {I, J, std::move(Runs), Score, std::move(Loops)};
    }
    if (!Best.Runs.empty()) {
      Used.insert(B[Best.B].Original);
      Result.push_back(std::move(Best));
    }
  }
  if (ShareLoopLatch && !Force && llvm::any_of(Result, [](const Pairing &Pair) {
        return Pair.Loops.has_value();
      }))
    retainLoopEntryRuns(A, B, Result);
  return Result;
}

SmallVector<Pairing> pairCompleteBlocks(ArrayRef<Block> A, ArrayRef<Block> B) {
  DenseMap<size_t, SmallVector<size_t>> BySize;
  for (auto [I, Left] : llvm::enumerate(A))
    if (!Left.Code.empty())
      BySize[Left.Code.size()].push_back(I);
  SmallVector<Pairing> Pairs;
  SmallVector<bool> Used(A.size());
  for (auto [J, Right] : llvm::enumerate(B)) {
    auto It = BySize.find(Right.Code.size());
    if (It == BySize.end())
      continue;
    for (size_t I : It->second) {
      const Block &Left = A[I];
      if (Used[I] || Left.OpcodeCounts != Right.OpcodeCounts ||
          !llvm::all_of(llvm::zip(Left.Code, Right.Code), [](auto Insts) {
            auto [L, R] = Insts;
            return canShare(*L, *R);
          }))
        continue;
      Used[I] = true;
      Pairs.push_back({I, J, {{0, 0, Right.Code.size()}},
                       static_cast<int64_t>(Right.Code.size()), std::nullopt});
      break;
    }
  }
  return Pairs;
}

class Emitter {
  const bool FuseMatchingCFG;
  const bool CompleteBlockAlignment;
  struct Side {
    Body Source;
    Type *ReturnType;
    SmallVector<unsigned> Parameters;
    DenseMap<BasicBlock *, BasicBlock *> Entries;

    explicit Side(Body Source)
        : Source(Source), ReturnType(Source.F->getReturnType()) {}
  };

  Function *Helper;
  BasicBlock *Entry;
  Argument *Tag;
  std::array<Side, 2> Sides;
  DenseMap<const Argument *, Argument *> Arguments;
  DenseMap<const Instruction *, AllocaInst *> Slots;
  SmallVector<AllocaInst *> Allocations;

  // Slots stand for SSA values across the newly introduced control-flow edges.
  // The final promotion reconstructs SSA over the merged graph.
  AllocaInst *slot(const Instruction *I) {
    if (auto *Existing = Slots.lookup(I))
      return Existing;
    IRBuilder<> B(Entry, Entry->begin());
    auto *A = B.CreateAlloca(I->getType(), nullptr, "value.slot");
    Allocations.push_back(A);
    Slots[I] = A;
    return A;
  }

  using Values = DenseMap<const Value *, Value *>;

  Value *read(const Value *V, const Values &Local, IRBuilder<> &B) {
    if (Value *Mapped = Local.lookup(V))
      return Mapped;
    if (auto *I = dyn_cast<Instruction>(V))
      return B.CreateLoad(I->getType(), slot(I), "value");
    if (auto *Arg = dyn_cast<Argument>(V))
      return Arguments.lookup(Arg);
    return const_cast<Value *>(V);
  }

  void define(const Instruction *Original, Instruction *New, Values &Local,
              IRBuilder<> &B) {
    if (Original->use_empty())
      return;
    Local[Original] = New;
    B.CreateStore(New, slot(Original));
  }

  Instruction *emit(const Instruction &Original, ArrayRef<Value *> Operands,
                    IRBuilder<> &B) {
    Instruction *New = Original.clone();
    New->dropUnknownNonDebugMetadata();
    New->setDebugLoc({});
    for (auto [I, V] : llvm::enumerate(Operands))
      New->setOperand(I, V);
    if (auto *CI = dyn_cast<CallInst>(New))
      if (CI->getTailCallKind() == CallInst::TCK_Tail)
        CI->setTailCallKind(CallInst::TCK_None);
    return B.Insert(New, Original.hasName() ? Original.getName() : "");
  }

  void emitPrivate(ArrayRef<Instruction *> Code, Values &Local,
                   IRBuilder<> &B) {
    for (auto *Original : Code) {
      SmallVector<Value *> Operands;
      for (Value *Op : Original->operand_values())
        Operands.push_back(read(Op, Local, B));
      auto *New = emit(*Original, Operands, B);
      define(Original, New, Local, B);
    }
  }

  BasicBlock *edge(unsigned S, BasicBlock *From, BasicBlock *To) {
    auto *Destination = Sides[S].Entries.lookup(To);
    if (To->phis().empty())
      return Destination;

    auto *Edge = BasicBlock::Create(Helper->getContext(), "phi.edge", Helper);
    IRBuilder<> B(Edge);
    SmallVector<std::pair<AllocaInst *, Value *>> Transfers;
    Values Local;
    for (PHINode &Phi : To->phis()) {
      if (Phi.use_empty())
        continue;
      // Read all incoming values before assigning the parallel PHI transfers.
      Transfers.emplace_back(
          slot(&Phi), read(Phi.getIncomingValueForBlock(From), Local, B));
    }
    for (auto [Slot, V] : Transfers)
      B.CreateStore(V, Slot);
    B.CreateBr(Destination);
    return Edge;
  }

  BasicBlock *sharedEdge(const Instruction &Left, const Instruction &Right,
                         unsigned Index, BasicBlock *Destination,
                         const Values &Local) {
    auto *L = Left.getSuccessor(Index), *R = Right.getSuccessor(Index);
    if (L->phis().empty() && R->phis().empty())
      return Destination;
    auto *Edge = BasicBlock::Create(Helper->getContext(), "phi.edge", Helper);
    IRBuilder<> B(Edge);
    SmallVector<std::pair<AllocaInst *, Value *>> Transfers;
    SmallDenseMap<AllocaInst *, size_t, 8> TransferIndex;
    // Compute every incoming value before committing the parallel transfers.
    // A paired PHI slot receives only the active variant's incoming value.
    for (const Instruction *Term : {&Left, &Right})
      for (PHINode &Phi : Term->getSuccessor(Index)->phis()) {
        if (Phi.use_empty())
          continue;
        auto *Slot = slot(&Phi);
        auto *Incoming =
            read(Phi.getIncomingValueForBlock(Term->getParent()), Local, B);
        auto [It, Added] = TransferIndex.try_emplace(Slot, Transfers.size());
        if (Added) {
          Transfers.emplace_back(Slot, Incoming);
        } else {
          auto &LeftIncoming = Transfers[It->second].second;
          LeftIncoming = B.CreateSelect(Tag, LeftIncoming, Incoming);
        }
      }
    for (auto [Slot, V] : Transfers)
      B.CreateStore(V, Slot);
    B.CreateBr(Destination);
    return Edge;
  }

  void terminate(unsigned S, BasicBlock *Original, const Values &Local,
                 IRBuilder<> &B) {
    Instruction *Term = Original->getTerminator();
    if (auto *Ret = dyn_cast<ReturnInst>(Term)) {
      Type *ResultTy = Helper->getReturnType();
      if (ResultTy->isVoidTy()) {
        B.CreateRetVoid();
        return;
      }
      Value *Result = PoisonValue::get(ResultTy);
      if (Value *Old = Ret->getReturnValue()) {
        Value *V = read(Old, Local, B);
        Result = packedReturn() ? B.CreateInsertValue(Result, V, S) : V;
      }
      B.CreateRet(Result);
      return;
    }

    SmallVector<Value *> Operands;
    DenseMap<BasicBlock *, BasicBlock *> Edges;
    for (Value *Op : Term->operand_values()) {
      if (auto *BB = dyn_cast<BasicBlock>(Op)) {
        auto It = Edges.find(BB);
        if (It == Edges.end())
          It = Edges.try_emplace(BB, edge(S, Original, BB)).first;
        Operands.push_back(It->second);
      } else {
        Operands.push_back(read(Op, Local, B));
      }
    }
    emit(*Term, Operands, B);
  }

  bool packedReturn() const {
    Type *A = Sides[0].ReturnType;
    Type *B = Sides[1].ReturnType;
    return A != B && !A->isVoidTy() && !B->isVoidTy();
  }

  struct PairStats {
    int64_t Shared = 0, Perfect = 0;
    int64_t OperandChoices = 0, OperandPHIs = 0, OperandSelects = 0;
    int64_t Splits = 0, Joins = 0, SharedLatches = 0;
    int64_t LoopCarriedPHIs = 0, PairedLoopCarriedValues = 0;

    void report(const Block &A, const Block &B) const {
      if (!MergeStats)
        return;
      reportStats(json::Object{
          {"phase", "block-pair"},
          {"left_block", A.Original->getName()},
          {"right_block", B.Original->getName()},
          {"left_payload", A.Code.size()},
          {"right_payload", B.Code.size()},
          {"shared", Shared},
          {"perfect", Perfect},
          {"operand_choices", OperandChoices},
          {"operand_phis", OperandPHIs},
          {"operand_selects", OperandSelects},
          {"split_dispatches", Splits},
          {"join_branches", Joins},
          {"shared_latches", SharedLatches},
          {"loop_carried_phis", LoopCarriedPHIs},
          {"paired_loop_carried_values", PairedLoopCarriedValues}});
    }
  };

  struct Incoming {
    IRBuilder<> &Builder;
    const Values &Local;
  };

  Value *joinOperands(Value *LOp, Value *ROp, Incoming Left, Incoming Right,
                      const Values &SharedLocal, IRBuilder<> &Shared,
                      PairStats &Stats) {
    BasicBlock *Join = Shared.GetInsertBlock();
    Value *LV = SharedLocal.lookup(LOp), *RV = SharedLocal.lookup(ROp);
    if (!LV)
      LV = read(LOp, Left.Local, Left.Builder);
    if (!RV)
      RV = read(ROp, Right.Local, Right.Builder);
    if (LV == RV)
      return LV;

    ++Stats.OperandChoices;
    if (Left.Builder.GetInsertBlock() != Join) {
      auto InJoin = [&](Value *V) {
        auto *Def = dyn_cast<Instruction>(V);
        return Def && Def->getParent() == Join;
      };
      auto JoinValues = [&](Value *LeftV, Value *RightV) {
        ++Stats.OperandPHIs;
        auto *Phi = PHINode::Create(LeftV->getType(), 2, "merge.operand",
                                    Join->begin());
        Phi->addIncoming(LeftV, Left.Builder.GetInsertBlock());
        Phi->addIncoming(RightV, Right.Builder.GetInsertBlock());
        return Phi;
      };

      bool LeftLocal = InJoin(LV), RightLocal = InJoin(RV);
      if (!LeftLocal && !RightLocal)
        return JoinValues(LV, RV);
      // Shared definitions are available only after the incoming edges.
      Value *Inactive = PoisonValue::get(LV->getType());
      if (LeftLocal && !RightLocal && !isa<Constant, Argument>(RV))
        RV = JoinValues(Inactive, RV);
      if (RightLocal && !LeftLocal && !isa<Constant, Argument>(LV))
        LV = JoinValues(LV, Inactive);
    }
    ++Stats.OperandSelects;
    return Shared.CreateSelect(Tag, LV, RV, "merge.operand.select");
  }

  Instruction *emitShared(Instruction *L, Instruction *R, Incoming Left,
                          Incoming Right, Values &SharedLocal,
                          IRBuilder<> &Shared, PairStats &Stats) {
    SmallVector<Value *> Operands;
    int64_t PreviousChoices = Stats.OperandChoices;
    for (unsigned I = 0; I < L->getNumOperands(); ++I)
      Operands.push_back(joinOperands(L->getOperand(I), R->getOperand(I),
                                      Left, Right, SharedLocal, Shared, Stats));

    ++Stats.Shared;
    Stats.Perfect += PreviousChoices == Stats.OperandChoices;
    auto *New = emit(*L, Operands, Shared);
    define(L, New, SharedLocal, Shared);
    define(R, New, SharedLocal, Shared);
    return New;
  }

  bool emitSharedReturn(const Block &A, const Block &B, Incoming Left,
                        Incoming Right, const Values &SharedLocal,
                        IRBuilder<> &Builder, PairStats &Stats) {
    auto *L = dyn_cast<ReturnInst>(A.Original->getTerminator());
    auto *R = dyn_cast<ReturnInst>(B.Original->getTerminator());
    if (!L || !R || Sides[0].ReturnType != Sides[1].ReturnType)
      return false;
    if (Value *Result = L->getReturnValue())
      Builder.CreateRet(joinOperands(Result, R->getReturnValue(), Left, Right,
                                      SharedLocal, Builder, Stats));
    else
      Builder.CreateRetVoid();
    return true;
  }

  void emitCompletePair(const Block &A, const Block &B, IRBuilder<> &Builder) {
    Values SharedLocal, Empty;
    PairStats Stats;
    Incoming Common{Builder, Empty};
    for (auto [L, R] : llvm::zip(A.Code, B.Code))
      emitShared(L, R, Common, Common, SharedLocal, Builder, Stats);

    const auto *L = A.Original->getTerminator();
    const auto *R = B.Original->getTerminator();
    auto SharedSuccessor = [&](unsigned I) -> BasicBlock * {
      auto *Left = L->getSuccessor(I);
      auto *Right = R->getSuccessor(I);
      if (!CompleteBlockAlignment &&
          (!Left->phis().empty() || !Right->phis().empty()))
        return nullptr;
      auto *Destination = Sides[0].Entries.lookup(Left);
      return Destination == Sides[1].Entries.lookup(Right) ? Destination
                                                         : nullptr;
    };
    if (emitSharedReturn(A, B, Common, Common, SharedLocal, Builder, Stats)) {
      Stats.report(A, B);
      return;
    }
    if (isa<UncondBrInst>(L) && isa<UncondBrInst>(R) &&
               SharedSuccessor(0)) {
      Builder.CreateBr(sharedEdge(*L, *R, 0, SharedSuccessor(0), SharedLocal));
    } else if (isa<CondBrInst>(L) && isa<CondBrInst>(R) &&
               SharedSuccessor(0) && SharedSuccessor(1)) {
      Value *Condition = joinOperands(
          cast<CondBrInst>(L)->getCondition(), cast<CondBrInst>(R)->getCondition(),
          Common, Common, SharedLocal, Builder, Stats);
      auto *True = sharedEdge(*L, *R, 0, SharedSuccessor(0), SharedLocal);
      auto *False = sharedEdge(*L, *R, 1, SharedSuccessor(1), SharedLocal);
      Builder.CreateCondBr(Condition, True, False);
    } else {
      auto *Left = BasicBlock::Create(Helper->getContext(), "left.exit", Helper);
      auto *Right = BasicBlock::Create(Helper->getContext(), "right.exit", Helper);
      Builder.CreateCondBr(Tag, Left, Right);
      IRBuilder<> LeftBuilder(Left), RightBuilder(Right);
      terminate(0, A.Original, SharedLocal, LeftBuilder);
      terminate(1, B.Original, SharedLocal, RightBuilder);
      ++Stats.Splits;
    }
    Stats.report(A, B);
  }

  void emitPair(const Block &A, const Block &B, ArrayRef<Run> Runs) {
    LLVMContext &C = Helper->getContext();
    IRBuilder<> LeftBuilder(Sides[0].Entries.lookup(A.Original));
    IRBuilder<> RightBuilder(Sides[1].Entries.lookup(B.Original));
    if (LeftBuilder.GetInsertBlock() == RightBuilder.GetInsertBlock()) {
      emitCompletePair(A, B, LeftBuilder);
      return;
    }
    Values LeftLocal, RightLocal, Empty;
    size_t LeftIndex = 0, RightIndex = 0;
    PairStats Stats;
    for (const Run &R : Runs) {
      emitPrivate(ArrayRef(A.Code).slice(LeftIndex, R.Left - LeftIndex),
                  LeftLocal, LeftBuilder);
      emitPrivate(ArrayRef(B.Code).slice(RightIndex, R.Right - RightIndex),
                  RightLocal, RightBuilder);

      auto *Shared = BasicBlock::Create(C, "merge.shared", Helper);
      IRBuilder<> SharedBuilder(Shared);
      Values SharedLocal;
      for (size_t I = 0; I < R.Count; ++I)
        emitShared(A.Code[R.Left + I], B.Code[R.Right + I],
                   {LeftBuilder, Empty}, {RightBuilder, Empty}, SharedLocal,
                   SharedBuilder, Stats);

      // A shared final run can return directly when both variants end here.
      // This removes an otherwise redundant tag dispatch and pair of exits.
      if (FuseMatchingCFG && R.Left + R.Count == A.Code.size() &&
          R.Right + R.Count == B.Code.size() &&
          emitSharedReturn(A, B, {LeftBuilder, Empty}, {RightBuilder, Empty},
                           SharedLocal, SharedBuilder, Stats)) {
          LeftBuilder.CreateBr(Shared);
          RightBuilder.CreateBr(Shared);
          Stats.Joins += 2;
          Stats.report(A, B);
          return;
      }

      LeftBuilder.CreateBr(Shared);
      RightBuilder.CreateBr(Shared);
      LeftBuilder.SetInsertPoint(BasicBlock::Create(C, "left.cont", Helper));
      RightBuilder.SetInsertPoint(BasicBlock::Create(C, "right.cont", Helper));
      SharedBuilder.CreateCondBr(Tag, LeftBuilder.GetInsertBlock(),
                                 RightBuilder.GetInsertBlock());
      ++Stats.Splits;
      Stats.Joins += 2;
      LeftLocal.clear();
      RightLocal.clear();
      LeftIndex = R.Left + R.Count;
      RightIndex = R.Right + R.Count;
    }

    emitPrivate(ArrayRef(A.Code).drop_front(LeftIndex), LeftLocal, LeftBuilder);
    emitPrivate(ArrayRef(B.Code).drop_front(RightIndex), RightLocal,
                RightBuilder);
    terminate(0, A.Original, LeftLocal, LeftBuilder);
    terminate(1, B.Original, RightLocal, RightBuilder);
    Stats.report(A, B);
  }

  void emitLoopPair(const Block &A, const Block &B, ArrayRef<Run> Runs,
                    const LoopPair &Loops) {
    const auto &[L, R] = Loops;

    LLVMContext &C = Helper->getContext();
    auto *Header = BasicBlock::Create(C, "merge.loop", Helper);
    IRBuilder<> LeftEntry(Sides[0].Entries.lookup(A.Original));
    IRBuilder<> RightEntry(Sides[1].Entries.lookup(B.Original));
    IRBuilder<> Common(Header);
    Values SharedLocal, Empty;
    PairStats Stats;
    struct State {
      PHINode *Left;
      PHINode *Right;
      PHINode *Shared;
    };
    SmallVector<State> Carried;
    auto AddState = [&](PHINode *LP, PHINode *RP) {
      Type *Ty = LP ? LP->getType() : RP->getType();
      auto *Phi = PHINode::Create(Ty, 3, "merge.loop.carried", Header->begin());
      Phi->addIncoming(LP ? read(LP, Empty, LeftEntry) : PoisonValue::get(Ty),
                       LeftEntry.GetInsertBlock());
      Phi->addIncoming(RP ? read(RP, Empty, RightEntry) : PoisonValue::get(Ty),
                       RightEntry.GetInsertBlock());
      if (LP)
        define(LP, Phi, SharedLocal, Common);
      if (RP)
        define(RP, Phi, SharedLocal, Common);
      Carried.push_back({LP, RP, Phi});
      ++Stats.LoopCarriedPHIs;
      Stats.PairedLoopCarriedValues += LP && RP;
    };

    // Pair the induction variables first, then carry the remaining values in
    // type-compatible lanes. The variant stays fixed during each invocation.
    AddState(L.Induction, R.Induction);
    SmallPtrSet<PHINode *, 8> UsedRight{R.Induction};
    for (PHINode &LP : A.Original->phis()) {
      if (&LP == L.Induction)
        continue;
      PHINode *Match = nullptr;
      for (PHINode &RP : B.Original->phis())
        if (!UsedRight.contains(&RP) && LP.getType() == RP.getType()) {
          Match = &RP;
          UsedRight.insert(Match);
          break;
        }
      AddState(&LP, Match);
    }
    for (PHINode &RP : B.Original->phis())
      if (!UsedRight.contains(&RP))
        AddState(nullptr, &RP);
    LeftEntry.CreateBr(Header);
    RightEntry.CreateBr(Header);
    Stats.Joins += 2;

    // The final two instructions are the common increment and comparison.
    // Restrict earlier matched runs to the loop payload.
    ArrayRef<Instruction *> LeftCode = ArrayRef(A.Code).drop_back(2);
    ArrayRef<Instruction *> RightCode = ArrayRef(B.Code).drop_back(2);
    size_t LeftIndex = 0, RightIndex = 0;
    auto EmitSegment =
        [&](ArrayRef<Instruction *> LeftGap, ArrayRef<Instruction *> RightGap,
            ArrayRef<Instruction *> LeftRun, ArrayRef<Instruction *> RightRun) {
          if (LeftGap.empty() && RightGap.empty()) {
            for (auto [LI, RI] : llvm::zip(LeftRun, RightRun))
              emitShared(LI, RI, {Common, Empty}, {Common, Empty}, SharedLocal,
                         Common, Stats);
            return;
          }
          auto *LeftBB = BasicBlock::Create(C, "merge.loop.left", Helper);
          auto *RightBB = BasicBlock::Create(C, "merge.loop.right", Helper);
          auto *Join = BasicBlock::Create(C, "merge.loop.join", Helper);
          Common.CreateCondBr(Tag, LeftBB, RightBB);
          ++Stats.Splits;
          IRBuilder<> Left(LeftBB), Right(RightBB);
          Values LeftLocal = SharedLocal, RightLocal = SharedLocal;
          emitPrivate(LeftGap, LeftLocal, Left);
          emitPrivate(RightGap, RightLocal, Right);
          Common.SetInsertPoint(Join);
          for (auto [LI, RI] : llvm::zip(LeftRun, RightRun))
            emitShared(LI, RI, {Left, LeftLocal}, {Right, RightLocal},
                       SharedLocal, Common, Stats);
          Left.CreateBr(Join);
          Right.CreateBr(Join);
          Stats.Joins += 2;
        };

    for (const Run &Run : Runs) {
      if (Run.Left >= LeftCode.size() || Run.Right >= RightCode.size())
        break;
      size_t Count = std::min({Run.Count, LeftCode.size() - Run.Left,
                               RightCode.size() - Run.Right});
      EmitSegment(LeftCode.slice(LeftIndex, Run.Left - LeftIndex),
                  RightCode.slice(RightIndex, Run.Right - RightIndex),
                  LeftCode.slice(Run.Left, Count),
                  RightCode.slice(Run.Right, Count));
      LeftIndex = Run.Left + Count;
      RightIndex = Run.Right + Count;
    }
    EmitSegment(LeftCode.drop_front(LeftIndex),
                RightCode.drop_front(RightIndex), {L.Step, L.Compare},
                {R.Step, R.Compare});

    // Update the shared PHIs directly on the single backedge. Side-local
    // results that crossed a join are available through temporary slots.
    for (State &S : Carried) {
      Value *LV = S.Left ? read(S.Left->getIncomingValueForBlock(A.Original),
                                SharedLocal, Common)
                         : nullptr;
      Value *RV = S.Right ? read(S.Right->getIncomingValueForBlock(B.Original),
                                 SharedLocal, Common)
                          : nullptr;
      Value *Next = LV ? LV : RV;
      if (LV && RV && LV != RV) {
        ++Stats.OperandChoices;
        ++Stats.OperandSelects;
        Next = Common.CreateSelect(Tag, LV, RV, "merge.loop.next");
      }
      S.Shared->addIncoming(Next, Common.GetInsertBlock());
    }

    auto *Exit = BasicBlock::Create(C, "merge.loop.exit", Helper);
    auto *LeftExit = L.Branch->getSuccessor(1 - L.Backedge);
    auto *RightExit = R.Branch->getSuccessor(1 - R.Backedge);
    Value *Condition = read(L.Compare, SharedLocal, Common);
    Common.CreateCondBr(Condition, L.Backedge == 0 ? Header : Exit,
                        L.Backedge == 0 ? Exit : Header);
    ++Stats.SharedLatches;

    IRBuilder<> ExitBuilder(Exit);
    auto ReturnsVoid = [](BasicBlock *BB) {
      auto *Ret = dyn_cast<ReturnInst>(BB->getTerminator());
      return BB->size() == 1 && Ret && !Ret->getReturnValue();
    };
    if (Helper->getReturnType()->isVoidTy() && ReturnsVoid(LeftExit) &&
        ReturnsVoid(RightExit)) {
      ExitBuilder.CreateRetVoid();
    } else {
      ExitBuilder.CreateCondBr(Tag, edge(0, A.Original, LeftExit),
                               edge(1, B.Original, RightExit));
      ++Stats.Splits;
    }
    Stats.report(A, B);
  }

public:
  Emitter(Module &M, Body A, Body B, ArrayRef<Attribute> CodegenAttributes,
          bool FuseCFG, bool CompleteBlockAlignment = false)
      : FuseMatchingCFG(FuseCFG),
        CompleteBlockAlignment(CompleteBlockAlignment),
        Sides{Side(A), Side(B)} {
    LLVMContext &C = M.getContext();
    SmallVector<Type *> ParameterTypes{Type::getInt1Ty(C)};
    SmallVector<bool> Used(A.F->arg_size());
    for (unsigned S = 0; S != 2; ++S) {
      for (Argument &Arg : Sides[S].Source.F->args()) {
        unsigned Index = ParameterTypes.size();
        if (S == 1) {
          // Pair existing slots by type, preferring the original ordinal.
          unsigned Ordinal = Arg.getArgNo();
          if (Ordinal < Used.size() && !Used[Ordinal] &&
              ParameterTypes[Ordinal + 1] == Arg.getType()) {
            Used[Ordinal] = true;
            Index = Ordinal + 1;
          } else {
            for (unsigned I = 0; I < Used.size(); ++I)
              if (!Used[I] && ParameterTypes[I + 1] == Arg.getType()) {
                Used[I] = true;
                Index = I + 1;
                break;
              }
          }
        }
        if (Index == ParameterTypes.size())
          ParameterTypes.push_back(Arg.getType());
        Sides[S].Parameters.push_back(Index);
      }
    }

    Type *LeftTy = A.F->getReturnType(), *RightTy = B.F->getReturnType();
    Type *Result = LeftTy->isVoidTy() ? RightTy : LeftTy;
    if (packedReturn())
      Result = StructType::get(C, {LeftTy, RightTy});

    Helper =
        Function::Create(FunctionType::get(Result, ParameterTypes, false),
                         GlobalValue::InternalLinkage, "mergereg.shared", M);
    for (Attribute Attr : CodegenAttributes)
      Helper->addFnAttr(Attr);
    Tag = Helper->getArg(0);
    Tag->setName("is.left");
    Entry = BasicBlock::Create(C, "entry", Helper);
    for (unsigned S = 0; S != 2; ++S) {
      auto &Side = Sides[S];
      for (Argument &Arg : Side.Source.F->args())
        Arguments[&Arg] = Helper->getArg(Side.Parameters[Arg.getArgNo()]);
      for (BasicBlock &BB : *Side.Source.F)
        Side.Entries[&BB] = BasicBlock::Create(C, BB.getName(), Helper);
    }
    IRBuilder<>(Entry).CreateCondBr(
        Tag, Sides[0].Entries.lookup(&A.F->getEntryBlock()),
        Sides[1].Entries.lookup(&B.F->getEntryBlock()));
  }

  Function &generate(ArrayRef<Block> A, ArrayRef<Block> B,
                     ArrayRef<Pairing> P) {
    std::array<ArrayRef<Block>, 2> Blocks{A, B};
    SmallPtrSet<BasicBlock *, 16> Paired;
    if (CompleteBlockAlignment)
      for (const Pairing &Pair : P) {
        const Block &L = A[Pair.A], &R = B[Pair.B];
        for (auto [Left, Right] :
             llvm::zip(L.Original->phis(), R.Original->phis()))
          if (Left.getType() == Right.getType() && !Left.use_empty() &&
              !Right.use_empty())
            Slots[&Right] = slot(&Left);
        for (auto [Left, Right] : llvm::zip(L.Code, R.Code))
          if (!Left->use_empty() && !Right->use_empty())
            Slots[Right] = slot(Left);
      }
    if (FuseMatchingCFG)
      for (const Pairing &Pair : P) {
        const Block &Left = A[Pair.A], &Right = B[Pair.B];
        if (Pair.Loops || Pair.Runs.size() != 1 ||
            Pair.Runs.front().Count != Left.Code.size() ||
            Pair.Runs.front().Count != Right.Code.size())
          continue;
        auto *LeftEntry = Sides[0].Entries.lookup(Left.Original);
        auto *&RightEntry = Sides[1].Entries[Right.Original];
        RightEntry->replaceAllUsesWith(LeftEntry);
        RightEntry->eraseFromParent();
        RightEntry = LeftEntry;
      }
    for (const Pairing &Pair : P) {
      if (Pair.Loops)
        emitLoopPair(A[Pair.A], B[Pair.B], Pair.Runs, *Pair.Loops);
      else
        emitPair(A[Pair.A], B[Pair.B], Pair.Runs);
      Paired.insert(A[Pair.A].Original);
      Paired.insert(B[Pair.B].Original);
    }
    for (unsigned S = 0; S != 2; ++S) {
      for (const Block &Block : Blocks[S]) {
        if (Paired.contains(Block.Original))
          continue;
        IRBuilder<> B(Sides[S].Entries.lookup(Block.Original));
        Values Local;
        emitPrivate(Block.Code, Local, B);
        terminate(S, Block.Original, Local, B);
      }
    }
    return *Helper;
  }

  void promote() {
    DominatorTree DT(*Helper);
    PromoteMemToReg(Allocations, DT);
  }

  SmallVector<Value *> callArguments(unsigned S, ArrayRef<Value *> Arguments) {
    SmallVector<Value *> Args{ConstantInt::get(Tag->getType(), S == 0)};
    for (const Argument &Formal : Helper->args())
      if (Formal.getArgNo() != 0)
        Args.push_back(PoisonValue::get(Formal.getType()));
    for (auto [I, Arg] : llvm::enumerate(Arguments))
      Args[Sides[S].Parameters[I]] = Arg;
    return Args;
  }

  Value *unpack(unsigned S, Value *V, IRBuilder<> &B) const {
    if (Sides[S].ReturnType->isVoidTy())
      return nullptr;
    return packedReturn() ? B.CreateExtractValue(V, S) : V;
  }
};

SmallVector<Attribute> codegenAttributes(const Function &F) {
  SmallVector<Attribute> Result;
  for (Attribute Attr : F.getAttributes().getFnAttrs()) {
    if (Attr.isStringAttribute()) {
      Result.push_back(Attr);
      continue;
    }
    switch (Attr.getKindAsEnum()) {
    case Attribute::StackProtect:
    case Attribute::StackProtectReq:
    case Attribute::StackProtectStrong:
    case Attribute::UWTable:
      Result.push_back(Attr);
      break;
    default:
      break;
    }
  }
  return Result;
}

void replaceBody(Body Source, unsigned S, Function &Helper, Emitter &Code) {
  Function *F = Source.F;
  SmallVector<Value *> Inputs;
  if (CallInst *Old = Source.Site) {
    Inputs.append(Old->arg_begin(), Old->arg_end());
    IRBuilder<> B(Old);
    auto *Call = B.CreateCall(&Helper, Code.callArguments(S, Inputs));
    if (Value *Result = Code.unpack(S, Call, B))
      Old->replaceAllUsesWith(Result);
    Old->eraseFromParent();
    F->eraseFromParent();
    return;
  }

  auto Linkage = F->getLinkage();
  F->deleteBody();
  F->setLinkage(Linkage);
  for (Argument &Arg : F->args())
    Inputs.push_back(&Arg);

  auto *Entry = BasicBlock::Create(F->getContext(), "entry", F);
  IRBuilder<> B(Entry);
  auto *Call = B.CreateCall(&Helper, Code.callArguments(S, Inputs));
  if (F->getReturnType() == Helper.getReturnType())
    Call->setTailCallKind(CallInst::TCK_Tail);
  if (Value *Result = Code.unpack(S, Call, B))
    B.CreateRet(Result);
  else
    B.CreateRetVoid();
}

bool canFuseInPlace(const Function &F) {
  for (const Instruction &I : instructions(F)) {
    if (I.getParent()->hasAddressTaken() || I.getParent()->isEHPad())
      return false;
    if (!supportedInstruction(I, true))
      return false;
  }
  return true;
}

SmallVector<BasicBlock *> entryBlocks(const Region &R) {
  SmallPtrSet<BasicBlock *, 16> Selected(R.Blocks.begin(), R.Blocks.end());
  SmallVector<BasicBlock *> Entries;
  for (BasicBlock *BB : R.Blocks)
    if (BB == &R.Parent->getEntryBlock() ||
        llvm::any_of(predecessors(BB), [&](BasicBlock *Pred) {
          return !Selected.contains(Pred);
        }))
      Entries.push_back(BB);
  return Entries;
}

void addInternalEdges(Region &R, ArrayRef<BasicBlock *> SplitEdges) {
  SmallPtrSet<BasicBlock *, 16> Selected(R.Blocks.begin(), R.Blocks.end());
  for (BasicBlock *Edge : SplitEdges)
    if (Selected.contains(Edge->getUniquePredecessor()) &&
        Selected.contains(Edge->getSingleSuccessor()))
      R.Blocks.push_back(Edge);
}

void routeEntries(Region &R) {
  if (R.isWhole())
    return;
  auto Entries = entryBlocks(R);
  if (Entries.size() == 1) {
    std::swap(R.Blocks.front(), *llvm::find(R.Blocks, Entries.front()));
    return;
  }

  Function *F = R.Parent;
  LLVMContext &C = F->getContext();
  SmallPtrSet<BasicBlock *, 16> Selected(R.Blocks.begin(), R.Blocks.end());
  auto *Dispatch = BasicBlock::Create(C, "region.dispatch", F);
  IRBuilder<> Builder(Dispatch);
  auto *Route =
      Builder.CreatePHI(Builder.getInt32Ty(), Entries.size(), "region.route");
  auto *Switch =
      Builder.CreateSwitch(Route, Entries.front(), Entries.size() - 1);
  for (auto [Index, Entry] : llvm::enumerate(Entries)) {
    auto *Gate = BasicBlock::Create(C, "region.enter", F);
    IRBuilder<>(Gate).CreateBr(Dispatch);
    auto *RouteID = Builder.getInt32(Index);
    Route->addIncoming(RouteID, Gate);
    if (Index != 0)
      Switch->addCase(RouteID, Entry);

    // Entry PHIs were lowered before adding edges. Redirect every incoming
    // edge, including repeated switch destinations, through the route gate.
    SmallPtrSet<BasicBlock *, 8> Incoming;
    for (BasicBlock *Pred : predecessors(Entry))
      if (Pred != Dispatch && !Selected.contains(Pred))
        Incoming.insert(Pred);
    for (BasicBlock *Pred : Incoming) {
      Instruction *Term = Pred->getTerminator();
      for (unsigned I = 0; I < Term->getNumSuccessors(); ++I)
        if (Term->getSuccessor(I) == Entry)
          Term->setSuccessor(I, Gate);
    }
  }
  R.Blocks.insert(R.Blocks.begin(), Dispatch);
}

Error prepareBoundaries(Region &A, Region &B, FunctionAnalysisManager &FAM) {
  std::array<Region *, 2> Regions{&A, &B};
  SmallPtrSet<Function *, 2> Parents;
  for (Region *R : Regions)
    if (entryBlocks(*R).size() > 1)
      Parents.insert(R->Parent);

  for (Function *F : Parents) {
    if (!canFuseInPlace(*F))
      return failure("unsupported surrounding CFG for multiple entries in @" +
                     F->getName());
    BasicBlock *OldEntry = &F->getEntryBlock();
    if (llvm::any_of(Regions, [&](const Region *R) {
          return R->Parent == F && llvm::is_contained(R->Blocks, OldEntry);
        })) {
      auto *Prologue =
          BasicBlock::Create(F->getContext(), "region.prologue", F, OldEntry);
      IRBuilder<>(Prologue).CreateBr(OldEntry);
    }

    SmallPtrSet<BasicBlock *, 16> Original;
    for (BasicBlock &BB : *F)
      Original.insert(&BB);
    // Redirecting entry edges can create structural paths which break
    // dominance. Lower PHIs and cross-block values before redirecting them.
    RegToMemPass().run(*F, FAM);
    FAM.invalidate(*F, PreservedAnalyses::none());
    SmallVector<BasicBlock *> SplitEdges;
    for (BasicBlock &BB : *F)
      if (!Original.contains(&BB))
        SplitEdges.push_back(&BB);
    for (Region *R : Regions)
      if (R->Parent == F)
        addInternalEdges(*R, SplitEdges);
  }

  routeEntries(A);
  routeEntries(B);
  if (verifyModule(*A.Parent->getParent(), &errs()))
    return failure("normalized region boundaries failed LLVM verification");
  return Error::success();
}

Error fuseInPlace(Body A, Body B, Function &Helper, Emitter &Code,
                  FunctionAnalysisManager &FAM) {
  Function *F = A.Site->getFunction();
  std::array<CallInst *, 2> Sites{A.Site, B.Site};

  // The funnel introduces structural paths between the two continuations.
  // Temporarily demote caller SSA so LLVM can rebuild dominance afterwards.
  for (CallInst *Site : Sites)
    Site->getParent()->splitBasicBlock(Site->getNextNode(), "merge.after.call");
  RegToMemPass().run(*F, FAM);
  FAM.invalidate(*F, PreservedAnalyses::none());

  LLVMContext &C = F->getContext();
  auto *Funnel = BasicBlock::Create(C, "merge.funnel", F);
  std::array<BasicBlock *, 2> In, Out;
  std::array<SmallVector<Value *>, 2> Args;
  for (unsigned S = 0; S != 2; ++S) {
    CallInst *Old = Sites[S];
    In[S] = Old->getParent();
    // A demoted call result can have a new store immediately after the call.
    Out[S] = In[S]->splitBasicBlock(Old->getNextNode(), "merge.resume");
    In[S]->getTerminator()->setSuccessor(0, Funnel);
    SmallVector<Value *> Inputs(Old->arg_begin(), Old->arg_end());
    Args[S] = Code.callArguments(S, Inputs);
  }

  IRBuilder<> Builder(Funnel);
  SmallVector<Value *> MergedArgs;
  for (unsigned I = 0; I < Args[0].size(); ++I) {
    if (Args[0][I] == Args[1][I]) {
      MergedArgs.push_back(Args[0][I]);
      continue;
    }
    auto *Phi = Builder.CreatePHI(Args[0][I]->getType(), 2, "merge.input");
    Phi->addIncoming(Args[0][I], In[0]);
    Phi->addIncoming(Args[1][I], In[1]);
    MergedArgs.push_back(Phi);
  }

  auto *Call = Builder.CreateCall(&Helper, MergedArgs);
  Builder.CreateCondBr(MergedArgs.front(), Out[0], Out[1]);
  for (unsigned S = 0; S != 2; ++S) {
    IRBuilder<> B(&Out[S]->front());
    if (Value *Result = Code.unpack(S, Call, B))
      Sites[S]->replaceAllUsesWith(Result);
    Sites[S]->eraseFromParent();
  }

  InlineFunctionInfo Info;
  auto Result = InlineFunction(*Call, Info);
  if (!Result.isSuccess())
    return failure("LLVM could not inline the shared region: " +
                   Twine(Result.getFailureReason()));

  A.F->eraseFromParent();
  B.F->eraseFromParent();
  Helper.eraseFromParent();
  return Error::success();
}

void simplify(Function &F, FunctionAnalysisManager &FAM) {
  FunctionPassManager Cleanup;
  // Conditional jump threading could clone the shared instruction runs back
  // into their incoming paths. Keep CFG cleanup from undoing the merge.
  SimplifyCFGOptions Options;
  Options.setSimplifyCondBranch(false);
  Cleanup.addPass(PromotePass());
  Cleanup.addPass(SimplifyCFGPass(Options));
  Cleanup.addPass(InstCombinePass());
  Cleanup.addPass(SimplifyCFGPass(Options));
  Cleanup.run(F, FAM);
}

Function *dropUnusedSelector(Function &Helper, FunctionAnalysisManager &FAM) {
  if (!Helper.getArg(0)->use_empty())
    return &Helper;
  SmallVector<CallInst *> Calls;
  for (User *U : Helper.users()) {
    auto *Call = dyn_cast<CallInst>(U);
    if (!Call || Call->getCalledFunction() != &Helper || Call->isMustTailCall() ||
        Call->hasOperandBundles())
      return &Helper;
    Calls.push_back(Call);
  }

  auto *Type = FunctionType::get(Helper.getReturnType(),
                                 Helper.getFunctionType()->params().drop_front(),
                                 false);
  auto *Replacement =
      Function::Create(Type, Helper.getLinkage(), "", *Helper.getParent());
  Replacement->takeName(&Helper);
  Replacement->copyAttributesFrom(&Helper);
  const auto Attributes = Helper.getAttributes();
  SmallVector<AttributeSet> Parameters;
  for (const Argument &Arg : llvm::drop_begin(Helper.args()))
    Parameters.push_back(Attributes.getParamAttrs(Arg.getArgNo()));
  Replacement->setAttributes(AttributeList::get(
      Helper.getContext(), Attributes.getFnAttrs(), Attributes.getRetAttrs(),
      Parameters));
  Replacement->splice(Replacement->begin(), &Helper);
  for (auto [Old, New] :
       llvm::zip(llvm::drop_begin(Helper.args()), Replacement->args()))
    Old.replaceAllUsesWith(&New);
  for (CallInst *Old : Calls) {
    SmallVector<Value *> Args(Old->arg_begin() + 1, Old->arg_end());
    auto *Call = IRBuilder<>(Old).CreateCall(Replacement, Args);
    Call->setCallingConv(Old->getCallingConv());
    Call->setTailCallKind(Old->getTailCallKind());
    Call->takeName(Old);
    Old->replaceAllUsesWith(Call);
    Old->eraseFromParent();
  }
  FAM.clear(Helper, Helper.getName());
  Helper.eraseFromParent();
  return Replacement;
}

int64_t sizeCost(const Function &F, const TargetTransformInfo &TTI) {
  int64_t Total = 0;
  for (const Instruction &I : instructions(F))
    if (!isa<DbgInfoIntrinsic>(I)) {
      auto Cost = TTI.getInstructionCost(&I, TargetTransformInfo::TCK_CodeSize);
      Total += Cost.isValid() ? Cost.getValue() : 1;
    }
  return Total;
}

int64_t sizeCost(const Module &M, const TargetMachine *Target = nullptr) {
  int64_t Total = 0;
  TargetTransformInfo GenericTTI(M.getDataLayout());
  for (const Function &F : M)
    if (!F.isDeclaration())
      Total += Target ? sizeCost(F, Target->getTargetTransformInfo(F))
                      : sizeCost(F, GenericTTI);
  return Total;
}

Expected<int64_t> emitObjectSize(Module &M, TargetMachine &Target,
                                 int64_t *TargetEstimate = nullptr) {
  M.setTargetTriple(Target.getTargetTriple());
  M.setDataLayout(Target.createDataLayout());
  if (TargetEstimate)
    *TargetEstimate = sizeCost(M, &Target);

  SmallVector<char, 0> Bytes;
  raw_svector_ostream Buffer(Bytes);
  legacy::PassManager Codegen;
  if (Target.addPassesToEmitFile(Codegen, Buffer, nullptr,
                                 CodeGenFileType::ObjectFile))
    return failure("the target cannot emit an object file");
  Codegen.run(M);

  auto Object = object::ObjectFile::createObjectFile(
      MemoryBufferRef(Buffer.str(), "mergereg.size.o"));
  if (!Object)
    return Object.takeError();
  int64_t Size = 0;
  for (const object::SectionRef &Section : (*Object)->sections())
    if (Section.isText())
      Size += Section.getSize();
  return Size;
}

Expected<int64_t> objectSize(const Module &M, TargetMachine &Target,
                             int64_t *TargetEstimate = nullptr) {
  return emitObjectSize(*CloneModule(M), Target, TargetEstimate);
}

#ifndef MERGEREG_LTO_PLUGIN
Expected<std::pair<int64_t, int64_t>> compareSize(const Module &Before,
                                                  const Module &After) {
  if (SizeTarget.empty()) {
    int64_t Original = sizeCost(Before), Merged = sizeCost(After);
    if (MergeStats)
      reportStats(json::Object{{"phase", "size-estimates"},
                               {"generic_before", Original},
                               {"generic_candidate", Merged}});
    return std::make_pair(Original, Merged);
  }

  InitializeAllTargetInfos();
  InitializeAllTargets();
  InitializeAllTargetMCs();
  InitializeAllAsmParsers();
  InitializeAllAsmPrinters();
  Triple TT(Triple::normalize(SizeTarget));
  std::string LookupError;
  const Target *T = TargetRegistry::lookupTarget(TT, LookupError);
  if (!T)
    return failure(LookupError);
  std::unique_ptr<TargetMachine> Target(T->createTargetMachine(
      TT, "", "", TargetOptions(), std::nullopt, Before.getCodeModel()));
  if (!Target)
    return failure("could not construct the target machine");
  if (!Before.getDataLayout().isDefault() &&
      !Target->isCompatibleDataLayout(Before.getDataLayout()))
    return failure("the size target has a different LLVM data layout");

  int64_t TargetBefore = 0, TargetAfter = 0;
  auto Original =
      objectSize(Before, *Target, MergeStats ? &TargetBefore : nullptr);
  if (!Original)
    return Original.takeError();
  auto Merged = objectSize(After, *Target, MergeStats ? &TargetAfter : nullptr);
  if (!Merged)
    return Merged.takeError();
  if (MergeStats)
    reportStats(json::Object{
        {"phase", "size-estimates"},
        {"generic_before", sizeCost(Before)},
        {"generic_candidate", sizeCost(After)},
        {"target_before", TargetBefore},
        {"target_candidate", TargetAfter}});
  return std::make_pair(*Original, *Merged);
}
#endif

json::Object countIR(ArrayRef<Function *> Functions) {
  int64_t Blocks = 0, Instructions = 0, Selects = 0, PHIs = 0;
  int64_t Branches = 0, ConditionalBranches = 0, Switches = 0;
  int64_t Loads = 0, Stores = 0, Calls = 0;
  for (const Function *F : Functions) {
    if (!F)
      continue;
    Blocks += F->size();
    for (const Instruction &I : instructions(*F)) {
      if (isa<DbgInfoIntrinsic>(I))
        continue;
      ++Instructions;
      Selects += isa<SelectInst>(I);
      PHIs += isa<PHINode>(I);
      bool IsConditionalBranch = isa<CondBrInst>(I);
      Branches += IsConditionalBranch || isa<UncondBrInst>(I);
      ConditionalBranches += IsConditionalBranch;
      Switches += isa<SwitchInst>(I);
      Loads += isa<LoadInst>(I);
      Stores += isa<StoreInst>(I);
      Calls += isa<CallBase>(I);
    }
  }
  return json::Object{
      {"blocks", Blocks},     {"instructions", Instructions},
      {"selects", Selects},   {"phis", PHIs},
      {"branches", Branches}, {"conditional_branches", ConditionalBranches},
      {"switches", Switches}, {"loads", Loads},
      {"stores", Stores},     {"calls", Calls}};
}

// Equivalent private functions can share a body directly. Keeping their CFG
// intact also avoids charging speculative dispatch and PHI spill costs to a
// rewrite that needs neither.
Function *shareEquivalentWholeFunctions(Function &Left, Function &Right) {
  if (!Left.hasLocalLinkage() || !Right.hasLocalLinkage() ||
      Left.hasAddressTaken() || Right.hasAddressTaken() ||
      Left.getFunctionType() != Right.getFunctionType() ||
      Left.getCallingConv() != Right.getCallingConv() ||
      Left.getAttributes() != Right.getAttributes())
    return nullptr;
  GlobalNumberState Globals;
  if (FunctionComparator(&Left, &Right, &Globals).compare() != 0)
    return nullptr;

  auto *Shared = Function::Create(Left.getFunctionType(), GlobalValue::InternalLinkage,
                                  Left.getAddressSpace(), "mergereg.shared", Left.getParent());
  Shared->copyAttributesFrom(&Left);
  Shared->setComdat(nullptr);
  ValueToValueMapTy Map;
  Map[&Left] = Shared;
  for (auto [Old, New] : llvm::zip(Left.args(), Shared->args()))
    Map[&Old] = &New;
  SmallVector<ReturnInst *> Returns;
  CloneFunctionInto(Shared, &Left, Map, CloneFunctionChangeType::GlobalChanges,
                    Returns);

  for (Function *F : {&Left, &Right}) {
    auto Linkage = F->getLinkage();
    F->deleteBody();
    F->setLinkage(Linkage);
    IRBuilder<> Builder(BasicBlock::Create(F->getContext(), "entry", F));
    SmallVector<Value *> Args;
    for (Argument &Arg : F->args())
      Args.push_back(&Arg);
    auto *Call = Builder.CreateCall(Shared, Args);
    Call->setCallingConv(Shared->getCallingConv());
    Call->setTailCallKind(CallInst::TCK_Tail);
    if (F->getReturnType()->isVoidTy())
      Builder.CreateRetVoid();
    else
      Builder.CreateRet(Call);
  }
  return Shared;
}

Expected<bool> merge(Module &M, StringRef LeftSelection,
                     StringRef RightSelection, bool VerifyWhole = true,
                     bool FuseMatchingCFG = UseLTOLowering,
                     Function **ResultHelper = nullptr,
                     bool AlignCompleteBlocks = false) {
  auto A = resolve(M, LeftSelection);
  if (!A)
    return A.takeError();
  auto B = resolve(M, RightSelection);
  if (!B)
    return B.takeError();
  if (A->Parent == B->Parent && (A->isWhole() || B->isWhole() ||
                                 llvm::any_of(A->Blocks, [&](BasicBlock *BB) {
                                   return llvm::is_contained(B->Blocks, BB);
                                 })))
    return failure("the input regions overlap");

  Function *OtherParent = A->Parent == B->Parent ? nullptr : B->Parent;
  json::Object Before;
  if (MergeStats)
    Before = countIR({A->Parent, OtherParent});

  // Moving instructions across function boundaries requires debug scopes and
  // assignment tracking to be rebuilt. Drop them in the participating
  // functions.
  stripDebugInfo(*A->Parent);
  stripDebugInfo(*B->Parent);

  if (Error Err = checkRegion(*A))
    return Err;
  if (Error Err = checkRegion(*B))
    return Err;
  auto Attrs = codegenAttributes(*A->Parent);
  if (Attrs != codegenAttributes(*B->Parent))
    return failure(
        "regions have different target, floating-point or frame attributes");

  if (UseLTOLowering && A->isWhole() && B->isWhole())
    if (auto *Shared = shareEquivalentWholeFunctions(*A->Parent, *B->Parent)) {
      if (ResultHelper)
        *ResultHelper = Shared;
      return true;
    }

  PassBuilder PB;
  LoopAnalysisManager LAM;
  FunctionAnalysisManager FAM;
  CGSCCAnalysisManager CGAM;
  ModuleAnalysisManager MAM;
  PB.registerLoopAnalyses(LAM);
  PB.registerFunctionAnalyses(FAM);
  PB.registerCGSCCAnalyses(CGAM);
  PB.registerModuleAnalyses(MAM);
  PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);
  if (Error Err = prepareBoundaries(*A, *B, FAM))
    return Err;

  auto LeftBody = normalize(*A);
  if (!LeftBody)
    return LeftBody.takeError();
  auto RightBody = normalize(*B);
  if (!RightBody)
    return RightBody.takeError();

  auto LeftBlocks = describe(*LeftBody->F),
       RightBlocks = describe(*RightBody->F);
  SmallVector<Pairing> Pairs;
  if (AlignCompleteBlocks && FuseMatchingCFG && A->isWhole() && B->isWhole() &&
      LeftBlocks.size() > 1 && RightBlocks.size() > 1)
    Pairs = pairCompleteBlocks(LeftBlocks, RightBlocks);
  const bool PairedComplete = !Pairs.empty();
  if (!PairedComplete)
    Pairs = pairBlocks(LeftBlocks, RightBlocks, FuseMatchingCFG);
  if (Pairs.empty())
    return false;

  Emitter Code(M, *LeftBody, *RightBody, Attrs, FuseMatchingCFG, PairedComplete);
  Function &Helper = Code.generate(LeftBlocks, RightBlocks, Pairs);
  if (verifyFunction(Helper, VerifyWhole ? &errs() : nullptr))
    return failure("generated helper failed LLVM verification");
  Code.promote();

  Function *RetainedHelper = nullptr;
  if (LeftBody->Site && RightBody->Site && A->Parent == B->Parent &&
      canFuseInPlace(*A->Parent)) {
    if (Error Err = fuseInPlace(*LeftBody, *RightBody, Helper, Code, FAM))
      return Err;
  } else {
    RetainedHelper = &Helper;
    replaceBody(*LeftBody, 0, Helper, Code);
    replaceBody(*RightBody, 1, Helper, Code);
    simplify(Helper, FAM);
    if (FuseMatchingCFG)
      RetainedHelper = dropUnusedSelector(Helper, FAM);
  }

  bool Invalid = VerifyWhole
                     ? verifyModule(M, &errs())
                     : verifyFunction(*A->Parent) ||
                           (OtherParent && verifyFunction(*OtherParent)) ||
                           (RetainedHelper && verifyFunction(*RetainedHelper));
  if (Invalid)
    return failure("rewritten control flow failed LLVM verification");
  simplify(*A->Parent, FAM);
  if (OtherParent)
    simplify(*OtherParent, FAM);
  if (MergeStats)
    reportStats(json::Object{
        {"phase", "cleanup"},
        {"placement", RetainedHelper ? "outlined" : "in-place"},
        {"before", std::move(Before)},
        {"candidate", countIR({A->Parent, OtherParent, RetainedHelper})}});
  if (ResultHelper)
    *ResultHelper = RetainedHelper;
  return true;
}

#include "RankRegions.inc"
#ifdef MERGEREG_LTO_PLUGIN
#include "MergeRegLTO.inc"
#endif
} // namespace

#ifdef MERGEREG_LTO_PLUGIN
extern "C" LLVM_ATTRIBUTE_WEAK ::llvm::PassPluginLibraryInfo
llvmGetPassPluginInfo() {
  return {LLVM_PLUGIN_API_VERSION, "MergeReg", LLVM_VERSION_STRING,
          registerMergeRegFullLTO};
}
#else
int main(int argc, char **argv) {
  InitLLVM Init(argc, argv);
  cl::ParseCommandLineOptions(argc, argv, "Merge two LLVM IR regions\n");
  LLVMContext C;
  SMDiagnostic Diagnostic;
  auto M = parseIRFile(Input, Diagnostic, C);
  if (!M) {
    Diagnostic.print(argv[0], errs());
    return 1;
  }
  if (verifyModule(*M, &errs()))
    return 1;

  if (RankMode != RankIndex::Off) {
    if (Left.getNumOccurrences() || Right.getNumOccurrences() || Force ||
        !SizeTarget.empty()) {
      errs() << "mergereg: rank mode takes no region selectors, --force, "
                "or --size-target\n";
      return 1;
    }
    if (Output != "-" &&
        (sys::fs::equivalent(Input, Output) ||
         (!RankWatch.empty() && sys::fs::equivalent(RankWatch, Output)))) {
      errs() << "mergereg: rank output must differ from the input and watch files\n";
      return 1;
    }
    std::error_code EC;
    ToolOutputFile Out(Output, EC, sys::fs::OF_Text);
    if (EC) {
      errs() << "mergereg: " << EC.message() << '\n';
      return 1;
    }
    if (Error Err = rankRegions(*M, Out.os())) {
      logAllUnhandledErrors(std::move(Err), errs(), "mergereg: ");
      return 1;
    }
    Out.keep();
    return 0;
  }
  if (Left.empty() || Right.empty()) {
    errs() << "mergereg: use both --left and --right, or --rank-candidates\n";
    return 1;
  }

  auto Candidate = CloneModule(*M);
  auto Merged = merge(*Candidate, Left, Right);
  if (!Merged) {
    logAllUnhandledErrors(Merged.takeError(), errs(), "mergereg: ");
    return 1;
  }
  if (*Merged && verifyModule(*Candidate, &errs()))
    return 1;

  if (!*Merged) {
    errs() << "mergereg: no profitable matching instruction runs\n";
  } else {
    auto Costs = compareSize(*M, *Candidate);
    if (!Costs) {
      logAllUnhandledErrors(Costs.takeError(), errs(), "mergereg: ");
      return 1;
    }
    auto [OriginalCost, MergedCost] = *Costs;
    bool Accept = Force || MergedCost < OriginalCost;
    if (Accept)
      M = std::move(Candidate);
    errs() << "mergereg: " << (Accept ? "merged" : "rejected by size model")
           << " (" << OriginalCost << " -> " << MergedCost
           << (SizeTarget.empty() ? " estimated IR units" : " text bytes")
           << ")\n";
  }

  std::error_code EC;
  ToolOutputFile Out(Output, EC, sys::fs::OF_Text);
  if (EC) {
    errs() << "mergereg: " << EC.message() << '\n';
    return 1;
  }
  M->print(Out.os(), nullptr);
  Out.keep();
}
#endif
