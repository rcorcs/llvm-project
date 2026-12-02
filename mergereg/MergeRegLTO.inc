unsigned readLTOLimit(const char *Name, unsigned Default) {
  const char *Text = std::getenv(Name);
  if (!Text)
    return Default;
  unsigned Limit;
  if (StringRef(Text).getAsInteger(10, Limit))
    report_fatal_error(Twine(Name) + " must be a nonnegative integer");
  return Limit;
}

Expected<std::unique_ptr<TargetMachine>> ltoSizeTarget(Module &M) {
  const Triple &TT = M.getTargetTriple();
  std::string LookupError;
  const Target *Backend = TargetRegistry::lookupTarget(TT, LookupError);
  if (!Backend)
    return failure(LookupError);
  // Use the module's ELF triple and its per-function target attributes.
  // The normal LTO backend subsequently emits the final linked object.
  std::unique_ptr<TargetMachine> Target(Backend->createTargetMachine(
      TT, "", "", TargetOptions(), Reloc::PIC_, M.getCodeModel()));
  if (!Target || !Target->isCompatibleDataLayout(M.getDataLayout()))
    return failure("could not create a size target for the LTO module");
  return Target;
}

// Visit fingerprints in HyFM's descending squared-magnitude order. Each
// query scans the full suffix for the nearest eligible fingerprints.
RankedSelectors rankWholeFunctions(
    Module &M, unsigned Partners, uint64_t &Comparisons,
    function_ref<bool(StringRef, StringRef)> CanTry) {
  struct Fingerprint {
    Function *F;
    std::array<unsigned, Instruction::OtherOpsEnd> Opcodes{};
    SmallVector<Attribute> Attrs;
    uint64_t Magnitude = 0;
  };
  SmallVector<Fingerprint, 0> Functions;
  for (Function &F : M) {
    if (F.isDeclaration() || !supportedFunction(F))
      continue;
    Fingerprint FP{&F, {}, codegenAttributes(F)};
    bool Legal = true;
    for (BasicBlock &BB : F) {
      Legal &= !BB.hasAddressTaken() && !BB.isEHPad();
      for (Instruction &I : BB) {
        if (isa<DbgInfoIntrinsic>(I))
          continue;
        Legal &= supportedInstruction(I, true);
        ++FP.Opcodes[I.getOpcode()];
      }
    }
    if (!Legal)
      continue;
    for (uint64_t Count : FP.Opcodes)
      FP.Magnitude += Count * Count;
    Functions.push_back(std::move(FP));
  }
  // HyFM inserts its initial candidates at the front of its list, then sorts
  // it stably. Match that tie order using the current module order.
  std::reverse(Functions.begin(), Functions.end());
  llvm::stable_sort(Functions, [](const auto &A, const auto &B) {
    return A.Magnitude > B.Magnitude;
  });

  RankedSelectors Pairs;
  for (unsigned I = 0; I < Functions.size(); ++I) {
    const auto &A = Functions[I];
    SmallVector<std::pair<uint64_t, unsigned>> Best;
    for (unsigned J = I + 1; J < Functions.size(); ++J) {
      const auto &B = Functions[J];
      if (A.Attrs != B.Attrs ||
          !CanTry(A.F->getName(), B.F->getName()))
        continue;
      ++Comparisons;
      uint64_t Distance = 0;
      for (unsigned Op = 0; Op < A.Opcodes.size(); ++Op) {
        unsigned X = A.Opcodes[Op], Y = B.Opcodes[Op];
        Distance += std::max(X, Y) - std::min(X, Y);
      }
      auto Match = std::make_pair(Distance, J);
      if (Best.size() == Partners && Match >= Best.back())
        continue;
      Best.insert(llvm::lower_bound(Best, Match), Match);
      if (Best.size() > Partners)
        Best.pop_back();
    }
    for (auto [Distance, J] : Best)
      Pairs.emplace_back(A.F->getName().str(), Functions[J].F->getName().str());
  }
  return Pairs;
}

using LTOSelection = RankedSelectors::value_type;

struct LTOTrial {
  LTOSelection Pair;
  bool FuseCFG;
  std::pair<unsigned, unsigned> IDs;
  std::optional<int64_t> CostSaving = std::nullopt;
};

StringRef selectionParent(StringRef Selection) {
  return Selection.split(':').first;
}

unsigned removeLocalWrappers(Module &M, ArrayRef<LTOTrial> Batch,
                             StringSet<> *Changed = nullptr,
                             const StringSet<> *Keep = nullptr) {
  unsigned Removed = 0;
  for (const auto &Trial : Batch) {
    const auto &[Left, Right] = Trial.Pair;
    if (StringRef(Left).contains(':') || StringRef(Right).contains(':'))
      continue;
    for (StringRef Name : {StringRef(Left), StringRef(Right)}) {
      if (Keep && Keep->contains(Name))
        continue;
      Function *F = M.getFunction(Name);
      if (!F || !F->hasLocalLinkage() || F->hasAddressTaken())
        continue;
      SmallVector<WeakTrackingVH> Calls;
      for (User *Use : F->users())
        if (auto *Call = dyn_cast<CallInst>(Use);
            Call && Call->getCalledFunction() == F && supportedCall(*Call) &&
            Call->getFunctionType() == F->getFunctionType())
          Calls.push_back(Call);
      // Inline only the new wrapper. The merged implementation stays shared.
      for (WeakTrackingVH &Handle : Calls)
        if (auto *Call = dyn_cast_or_null<CallInst>(Handle)) {
          InlineFunctionInfo Info;
          Function *Caller = Call->getFunction();
          if (InlineFunction(*Call, Info).isSuccess() && Changed)
            Changed->insert(Caller->getName());
        }
      if (F->use_empty()) {
        F->eraseFromParent();
        ++Removed;
      }
    }
  }
  return Removed;
}

// Clone the measured bodies and materialize their referenced declarations on
// demand. Trial mutations stay in the scratch module until a merge is accepted.
class TrialDeclarations : public ValueMaterializer {
  Module &Dest;
  const SmallPtrSetImpl<const Function *> &Definitions;

public:
  TrialDeclarations(Module &Dest,
                    const SmallPtrSetImpl<const Function *> &Definitions)
      : Dest(Dest), Definitions(Definitions) {}

  Value *materialize(Value *V) override {
    auto *GV = dyn_cast<GlobalValue>(V);
    if (!GV)
      return nullptr;
    if (auto *F = dyn_cast<Function>(GV)) {
      auto Linkage = F->isDeclaration() || Definitions.contains(F)
                         ? F->getLinkage()
                         : GlobalValue::ExternalLinkage;
      auto *Copy = Function::Create(F->getFunctionType(), Linkage,
                                    F->getAddressSpace(), F->getName(), &Dest);
      Copy->copyAttributesFrom(F);
      Copy->setLinkage(Linkage);
      Copy->setComdat(nullptr);
      if (!Definitions.contains(F))
        Copy->setPersonalityFn(nullptr);
      return Copy;
    }
    if (auto *Fty = dyn_cast<FunctionType>(GV->getValueType()))
      return Function::Create(Fty, GlobalValue::ExternalLinkage,
                              GV->getAddressSpace(), GV->getName(), &Dest);

    auto *G = dyn_cast<GlobalVariable>(GV);
    auto Linkage = G && G->isDeclaration() ? G->getLinkage()
                                           : GlobalValue::ExternalLinkage;
    auto *Copy = new GlobalVariable(
        Dest, GV->getValueType(), G && G->isConstant(), Linkage, nullptr,
        GV->getName(), nullptr, GV->getThreadLocalMode(), GV->getAddressSpace());
    if (G) {
      Copy->copyAttributesFrom(G);
      Copy->setLinkage(Linkage);
      Copy->setComdat(nullptr);
    }
    return Copy;
  }
};

std::unique_ptr<Module> cloneTrialFunctions(Module &M,
                                            ArrayRef<StringRef> Selections,
                                            ArrayRef<StringRef> Wrappers,
                                            std::string *Scope = nullptr) {
  SmallPtrSet<const Function *, 8> Definitions;
  for (StringRef Selection : Selections) {
    auto *F = M.getFunction(selectionParent(Selection));
    if (!F || F->isDeclaration())
      return nullptr;
    Definitions.insert(F);
  }
  // Whole-function merges may remove wrappers and change their callers.
  for (StringRef Name : Wrappers) {
    auto *F = M.getFunction(Name);
    if (F && F->hasLocalLinkage() && !F->hasAddressTaken())
      for (User *Use : F->users())
        if (auto *Call = dyn_cast<CallInst>(Use);
            Call && Call->getCalledFunction() == F && supportedCall(*Call))
          Definitions.insert(Call->getFunction());
  }
  SmallVector<StringRef> Names;
  for (const Function *F : Definitions)
    Names.push_back(F->getName());
  llvm::sort(Names);
  if (Scope)
    for (StringRef Name : Names) {
      *Scope += utostr(Name.size());
      *Scope += ':';
      Scope->append(Name.begin(), Name.end());
    }
  // Block addresses can refer to a definition outside the measured scope.
  // Skip such scopes.
  SmallPtrSet<const Constant *, 16> Seen;
  SmallVector<const Constant *> Work;
  for (const Function *F : Definitions) {
    // A block address can be used outside these definitions, in which case
    // the copy would hide its address-taken status from the merge.
    if (llvm::any_of(*F, [](const BasicBlock &BB) {
          return BB.hasAddressTaken();
        }))
      return nullptr;
    for (const Instruction &I : instructions(*F))
      for (const Value *Op : I.operand_values())
        if (auto *C = dyn_cast<Constant>(Op); C && !isa<GlobalValue>(C))
          Work.push_back(C);
  }
  while (!Work.empty()) {
    const Constant *C = Work.pop_back_val();
    if (!Seen.insert(C).second)
      continue;
    if (isa<BlockAddress>(C))
      return nullptr;
    for (const Value *Op : C->operand_values())
      if (auto *Child = dyn_cast<Constant>(Op); Child && !isa<GlobalValue>(Child))
        Work.push_back(Child);
  }

  auto Trial = std::make_unique<Module>(M.getModuleIdentifier(), M.getContext());
  Trial->setSourceFileName(M.getSourceFileName());
  Trial->setDataLayout(M.getDataLayout());
  Trial->setTargetTriple(M.getTargetTriple());
  Trial->setModuleInlineAsm(M.getModuleInlineAsm());
  ValueToValueMapTy VMap;
  TrialDeclarations Declarations(*Trial, Definitions);
  for (StringRef Name : Names) {
    Function *F = M.getFunction(Name);
    VMap[F] = Declarations.materialize(F);
  }
  for (StringRef Name : Names) {
    Function *F = M.getFunction(Name);
    auto *Copy = cast<Function>(VMap[F]);
    for (auto [Old, New] : llvm::zip(F->args(), Copy->args())) {
      New.setName(Old.getName());
      VMap[&Old] = &New;
    }
    SmallVector<ReturnInst *> Returns;
    CloneFunctionInto(Copy, F, VMap, CloneFunctionChangeType::DifferentModule,
                      Returns, "", nullptr, nullptr, &Declarations);
    if (const Comdat *Group = F->getComdat()) {
      auto *LocalGroup = Trial->getOrInsertComdat(Group->getName());
      LocalGroup->setSelectionKind(Group->getSelectionKind());
      Copy->setComdat(LocalGroup);
    }
  }
  if (const auto *Flags = M.getModuleFlagsMetadata()) {
    auto *Copy = Trial->getOrInsertModuleFlagsMetadata();
    for (const MDNode *Flag : Flags->operands())
      Copy->addOperand(MapMetadata(Flag, VMap, RF_None, nullptr, &Declarations));
  }
  return Trial;
}

std::unique_ptr<Module> cloneTrialFunctions(Module &M,
                                            ArrayRef<StringRef> Selections,
                                            bool IncludeCallers,
                                            std::string &Scope) {
  SmallVector<StringRef> Wrappers;
  if (IncludeCallers)
    for (StringRef Selection : Selections)
      Wrappers.push_back(selectionParent(Selection));
  return cloneTrialFunctions(M, Selections, Wrappers, &Scope);
}

std::unique_ptr<Module> cloneTrialFunctions(Module &M, const LTOSelection &Pair,
                                            std::string &Scope) {
  const bool WholePair = !StringRef(Pair.first).contains(':') &&
                         !StringRef(Pair.second).contains(':');
  return cloneTrialFunctions(M, {Pair.first, Pair.second}, WholePair, Scope);
}

#ifdef MERGEREG_HAVE_REFERENCE_SEARCH
RankedSelectors referenceBranches(Module &M, TargetMachine &Target,
                                  unsigned &Replication) {
  RankedSelectors Pairs;
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    DominatorTree DT(F);
    PostDominatorTree PDT(F);
    auto TTI = Target.getTargetTransformInfo(F);
    ModuleSlotTracker Slots(&M);
    Slots.incorporateFunction(F);
    auto Selector = [&](ArrayRef<BasicBlock *> Blocks) {
      std::string Key = F.getName().str() + ':';
      for (auto [Index, BB] : llvm::enumerate(Blocks)) {
        if (Index)
          Key += ',';
        if (BB->hasName())
          Key += BB->getName();
        else
          Key += utostr(Slots.getLocalSlot(BB));
      }
      return Key;
    };
    mergereg_reference::branchCandidates(
        F, DT, PDT, TTI,
        [&](ArrayRef<BasicBlock *> Left, ArrayRef<BasicBlock *> Right,
            bool NeedsReplication) {
          if (NeedsReplication)
            ++Replication;
          else
            Pairs.emplace_back(Selector(Left), Selector(Right));
        });
  }
  return Pairs;
}
#endif

// The adjustable costs use fifths of one TTI cost unit.
struct LTOCostWeights {
  unsigned PhiEdge = 3;
  unsigned Select = 0;
  unsigned Thunk = 10;
  unsigned Argument = 5;
};

class LTOMergeTrials {
  using Clock = std::chrono::steady_clock;
  // Use fifths of a TTI unit for fractional PHI-edge costs.
  static constexpr int64_t CostUnit = 5;

  Module &M;
  std::unique_ptr<TargetMachine> Target;
  StringMap<unsigned> Revisions;
  struct CandidateState {
    unsigned Revision;
    unsigned ID;
  };
  StringMap<CandidateState> Candidates;
  SmallVector<unsigned> Attempts;
  DenseSet<std::pair<unsigned, unsigned>> Tried;
  const unsigned AttemptLimit;
  const unsigned RegionMarginPercent;
  const LTOCostWeights Weights;
  const unsigned PhiMarginEdgeThreshold;
  const bool AlignCompleteBlocks;
  const bool ShowProgress = std::getenv("MERGEREG_LTO_PROGRESS") != nullptr;

  StringSet<> wrappersToKeep(ArrayRef<LTOTrial> Batch) {
    StringSet<> Keep;
    for (const auto &Trial : Batch) {
      const auto &[Left, Right] = Trial.Pair;
      if (StringRef(Left).contains(':') || StringRef(Right).contains(':'))
        continue;
      for (StringRef Name : {StringRef(Left), StringRef(Right)}) {
        const Function *F = M.getFunction(Name);
        if (!F || !F->hasLocalLinkage())
          continue;
        // The slice omits uses outside the cloned definitions. Only remove a
        // wrapper if the scope accounts for all of its original users.
        auto UnmodeledUse = [&](const User *U) {
          const auto *Call = dyn_cast<CallInst>(U);
          return !Call || Call->getCalledFunction() != F ||
                 !supportedCall(*Call) ||
                 Call->getFunctionType() != F->getFunctionType();
        };
        if (F->hasAddressTaken() || llvm::any_of(F->users(), UnmodeledUse))
          Keep.insert(Name);
      }
    }
    return Keep;
  }

  std::unique_ptr<Module> cloneBatchFunctions(ArrayRef<LTOTrial> Batch,
                                              const StringSet<> &Keep) {
    SmallVector<StringRef> Selections, Wrappers;
    for (const auto &Trial : Batch) {
      const auto &[Left, Right] = Trial.Pair;
      Selections.append({Left, Right});
      if (!StringRef(Left).contains(':') && !StringRef(Right).contains(':'))
        for (StringRef Name : {StringRef(Left), StringRef(Right)})
          if (!Keep.contains(Name))
            Wrappers.push_back(Name);
    }
    return cloneTrialFunctions(M, Selections, Wrappers);
  }

  std::optional<unsigned> currentID(StringRef Selector) const {
    auto It = Candidates.find(Selector);
    if (It == Candidates.end() ||
        It->second.Revision != Revisions.lookup(selectionParent(Selector)))
      return std::nullopt;
    return It->second.ID;
  }

  unsigned candidateID(StringRef Selector) {
    if (auto ID = currentID(Selector))
      return *ID;
    unsigned ID = Attempts.size();
    Candidates[Selector] = {Revisions.lookup(selectionParent(Selector)), ID};
    Attempts.push_back(0);
    return ID;
  }

  bool prepareTarget() {
    if (Target)
      return true;
    auto SizeTarget = ltoSizeTarget(M);
    if (!SizeTarget) {
      logAllUnhandledErrors(SizeTarget.takeError(), errs(), "mergereg-lto: ");
      FailedToMeasure = true;
      return false;
    }
    Target = std::move(*SizeTarget);
    return true;
  }

  struct EstimatedCost {
    int64_t Instructions = 0, RegionOverhead = 0;
    int64_t PhiEdges = 0, PhiNodes = 0;
    unsigned Blocks = 0, Selects = 0, StackSlots = 0, Calls = 0;
  };

  static bool isForwardingThunk(const CallInst &Call) {
    const Function &F = *Call.getFunction();
    if (!Call.isTailCall() || Call.getFunctionType() != F.getFunctionType() ||
        Call.getCallingConv() != F.getCallingConv() ||
        F.size() != 1 || F.getInstructionCount() != 2)
      return false;
    const auto *Return = dyn_cast<ReturnInst>(F.getEntryBlock().getTerminator());
    if (!Return || (Return->getReturnValue() && Return->getReturnValue() != &Call))
      return false;
    for (auto [Value, Arg] : llvm::zip(Call.args(), F.args()))
      if (Value.get() != &Arg)
        return false;
    return true;
  }

  void addFunctionCost(const Function &F, EstimatedCost &Cost) const {
    auto IsMergeHelper = [](const Function &Fn) {
      return Fn.hasLocalLinkage() && Fn.getName().starts_with("mergereg.shared");
    };
    auto TTI = Target->getTargetTransformInfo(F);
    // Reserve entry and exit instructions for an outlined helper. Its IR
    // does not explicitly contain register saves or frame adjustments.
    if (IsMergeHelper(F)) {
      const bool LeafBlock = F.size() == 1 && llvm::none_of(instructions(F), [](const Instruction &I) {
        return isa<CallBase, AllocaInst>(I);
      });
      if (!LeafBlock)
        Cost.RegionOverhead += 4 * CostUnit;
    }
    for (const BasicBlock &BB : F) {
      // A new CFG block can need a transfer or layout padding even when TTI
      // assigns individual terminators little or no cost.
      ++Cost.Blocks;
      for (const Instruction &I : BB) {
        if (isa<DbgInfoIntrinsic>(I))
          continue;
        if (const auto *Phi = dyn_cast<PHINode>(&I)) {
          // Copies at newly introduced join edges are particularly common
          // after region extraction and demotion of cross-block values.
          Cost.PhiEdges += Phi->getNumIncomingValues();
          ++Cost.PhiNodes;
          continue;
        }
        auto InstructionCost = TTI.getInstructionCost(&I, TargetTransformInfo::TCK_CodeSize);
        int64_t Units = InstructionCost.isValid() ? InstructionCost.getValue() : 1;
        Cost.Selects += isa<SelectInst>(I);
        if (const auto *Call = dyn_cast<CallBase>(&I)) {
          ++Cost.Calls;
          const Function *Callee = Call->getCalledFunction();
          if (Callee && IsMergeHelper(*Callee)) {
            // Whole-function merging follows HyFM's retained thunk charge.
            const bool Wrapper = F.size() == 1 && llvm::all_of(BB, [&](const Instruction &J) {
              return &J == &I || isa<ReturnInst, ExtractValueInst, DbgInfoIntrinsic>(J);
            });
            const auto *Tail = dyn_cast<CallInst>(Call);
            int64_t Overhead = Tail && isForwardingThunk(*Tail)
                                   ? CostUnit
                                   : Weights.Thunk + int64_t(Weights.Argument) * int64_t(Call->arg_size());
            int64_t Additional = std::max<int64_t>(0, Overhead - CostUnit * Units);
            if (Wrapper)
              Cost.Instructions += Additional;
            else
              Cost.RegionOverhead += Additional;
          }
        }
        if (isa<AllocaInst>(I)) {
          ++Cost.StackSlots;
          Cost.RegionOverhead += CostUnit * std::max<int64_t>(0, 1 - Units);
        }
        Cost.Instructions += CostUnit * Units;
      }
    }
  }

  EstimatedCost estimateScopeCost(const Module &Scope) const {
    EstimatedCost Total;
    for (const Function &F : Scope)
      if (!F.isDeclaration())
        addFunctionCost(F, Total);
    return Total;
  }

  struct RegionMargin {
    int64_t Cost;
    bool SingleEntryPair;
  };

  static bool involvesRegion(const LTOTrial &Trial) {
    return StringRef(Trial.Pair.first).contains(':') ||
           StringRef(Trial.Pair.second).contains(':');
  }

  Expected<RegionMargin> requiredSaving(Module &Scope, const LTOTrial &Trial) const {
    const auto &[Left, Right] = Trial.Pair;
    if (!involvesRegion(Trial))
      return RegionMargin{0, false};
    int64_t Instructions = 0;
    bool SingleEntryPair = selectionParent(Left) == selectionParent(Right);
    for (StringRef Selection : {StringRef(Left), StringRef(Right)}) {
      auto R = resolve(Scope, Selection);
      if (!R)
        return R.takeError();
      if (R->isWhole()) {
        Instructions += R->Parent->getInstructionCount();
        SingleEntryPair = false;
        continue;
      }
      SingleEntryPair &= entryBlocks(*R).size() == 1;
      for (const BasicBlock *BB : R->Blocks)
        Instructions += llvm::count_if(*BB, [](const Instruction &I) {
          return !isa<DbgInfoIntrinsic>(I);
        });
    }
    // Keep a buffer for region-boundary costs that are estimated only after
    // register allocation and branch layout in the actual backend.
    return RegionMargin{std::max<int64_t>(4 * CostUnit,
                                         divideCeil(Instructions * RegionMarginPercent * CostUnit, 100)),
                        SingleEntryPair};
  }

  std::optional<int64_t> estimateCostSaving(ArrayRef<LTOTrial> Batch,
                                            size_t &FailedAt) {
    FailedAt = Batch.size();
    auto Keep = wrappersToKeep(Batch);
    auto Trial = cloneBatchFunctions(Batch, Keep);
    if (!Trial || verifyModule(*Trial)) {
      ++UnavailableScopes;
      return std::nullopt;
    }
    const bool RegionTrial = llvm::any_of(Batch, involvesRegion);
    auto Before = estimateScopeCost(*Trial);
    int64_t Margin = 0;
    bool SimpleInPlace = true;
    for (auto [Index, TrialPair] : llvm::enumerate(Batch)) {
      auto Required = requiredSaving(*Trial, TrialPair);
      if (!Required) {
        consumeError(Required.takeError());
        ++FailedRewrites;
        FailedAt = Index;
        return std::nullopt;
      }
      Margin += Required->Cost;
      ++IRAttempts;
      Function *Helper = nullptr;
      auto Changed = merge(*Trial, TrialPair.Pair.first, TrialPair.Pair.second,
                           false, TrialPair.FuseCFG, &Helper, AlignCompleteBlocks);
      if (!Changed || !*Changed) {
        if (!Changed)
          consumeError(Changed.takeError());
        ++FailedRewrites;
        FailedAt = Index;
        return std::nullopt;
      }
      SimpleInPlace &= Required->SingleEntryPair && !Helper;
    }
    removeLocalWrappers(*Trial, Batch, nullptr, &Keep);
    if (verifyModule(*Trial)) {
      ++FailedRewrites;
      return std::nullopt;
    }
    auto After = estimateScopeCost(*Trial);
    const int64_t AddedPhiEdges = std::max<int64_t>(0, After.PhiEdges - Before.PhiEdges);
    // Region cleanup can eliminate many PHIs while leaving equivalent
    // machine-code moves in the parent. In that case only charge growth.
    const bool AddsManyPhiEdges =
        PhiMarginEdgeThreshold != 0 && AddedPhiEdges >= PhiMarginEdgeThreshold;
    if (SimpleInPlace && After.Selects <= Before.Selects && After.StackSlots <= Before.StackSlots &&
        After.Calls <= Before.Calls && !AddsManyPhiEdges)
      Margin = CostUnit * Batch.size();
    int64_t AddedBlocks = std::max<int64_t>(0, int64_t(After.Blocks) - Before.Blocks);
    const bool ExpandsCFG = AddedBlocks != 0 || After.StackSlots > Before.StackSlots;
    int64_t AddedSelects = std::max<int64_t>(0, int64_t(After.Selects) - Before.Selects);
    int64_t Saving = Before.Instructions - After.Instructions - Weights.Select * AddedSelects;
    if (!RegionTrial && !ExpandsCFG)
      return Saving - (After.PhiNodes - Before.PhiNodes);
    // The additional CFG charge is a reserve for transfers and padding.
    // Removing a block alone earns no credit from that reserve.
    return Saving + Before.RegionOverhead - After.RegionOverhead -
           CostUnit * AddedBlocks - Weights.PhiEdge * AddedPhiEdges - Margin;
  }

  bool screenPair(LTOTrial &Candidate) {
    ++ScreenAttempts;
    if (!prepareTarget())
      return false;
    auto Start = Clock::now();
    size_t FailedAt;
    Candidate.CostSaving = estimateCostSaving({Candidate}, FailedAt);
    if (!Candidate.CostSaving || *Candidate.CostSaving <= 0) {
      // Retry with separate CFG entries if sharing introduces excess overhead.
      Candidate.FuseCFG = false;
      Candidate.CostSaving = estimateCostSaving({Candidate}, FailedAt);
    }
    ScreenMilliseconds +=
        std::chrono::duration<double, std::milli>(Clock::now() - Start).count();
    if (Candidate.CostSaving && *Candidate.CostSaving > 0)
      return true;
    ++ScreenRejected;
    return false;
  }

  std::optional<int64_t> measureBatch(SmallVectorImpl<LTOTrial> &Batch,
                                      bool Fresh) {
    if (Fresh && Batch.size() == 1) {
      ++CostTrials;
      return Batch.front().CostSaving;
    }
    // A failed rewrite can modify the trial. Discard it and try a fresh scope
    // for the remaining pairs.
    while (!Batch.empty()) {
      size_t FailedAt;
      ++CostTrials;
      auto Saving = estimateCostSaving(Batch, FailedAt);
      if (FailedAt == Batch.size())
        return Saving;
      Batch.erase(Batch.begin() + FailedAt);
    }
    return std::nullopt;
  }

  void applyBatch(SmallVector<LTOTrial> Batch, bool RerankAfterAccept,
                  Function **ResultHelper = nullptr, bool Fresh = true) {
    if (Batch.empty() || FailedToMeasure)
      return;

    auto Saving = measureBatch(Batch, Fresh);
    if (!Saving)
      return;
    if (*Saving <= 0) {
      ++RejectedBatches;
      if (ShowProgress)
        errs() << "mergereg-progress: rejected " << Batch.size()
               << " pairs at TTI trial " << CostTrials
               << ", TTI cost saved " << static_cast<double>(*Saving) / CostUnit << '\n';
      if (Batch.size() > 1) {
        size_t Middle = Batch.size() / 2;
        SmallVector<LTOTrial> Tail(Batch.begin() + Middle, Batch.end());
        Batch.resize(Middle);
        auto Retry = [&](SmallVector<LTOTrial> Half) {
          llvm::erase_if(Half, [&](const LTOTrial &Trial) {
            return Attempts[Trial.IDs.first] >= AttemptLimit ||
                   Attempts[Trial.IDs.second] >= AttemptLimit;
          });
          for (const LTOTrial &Trial : Half) {
            ++Attempts[Trial.IDs.first];
            ++Attempts[Trial.IDs.second];
          }
          applyBatch(std::move(Half), RerankAfterAccept, nullptr, false);
        };
        size_t FirstAccepted = Accepted.size();
        Retry(std::move(Batch));
        if (!RerankAfterAccept || Accepted.size() == FirstAccepted)
          Retry(std::move(Tail));
      }
      return;
    }

    auto Keep = wrappersToKeep(Batch);
    StringSet<> Changed;
    for (const auto &Trial : Batch) {
      const auto &[Left, Right] = Trial.Pair;
      auto Applied = merge(M, Left, Right, false, Trial.FuseCFG, ResultHelper,
                           AlignCompleteBlocks);
      if (!Applied)
        report_fatal_error(Twine("MergeReg LTO replay failed: ") +
                           toString(Applied.takeError()));
      if (!*Applied)
        report_fatal_error("MergeReg LTO replay did not reproduce the merge");
      Changed.insert(selectionParent(Left));
      Changed.insert(selectionParent(Right));
      Accepted.push_back({Left, Right});
      ConservativeMerges += !Trial.FuseCFG;
    }
    RemovedWrappers += removeLocalWrappers(M, Batch, &Changed, &Keep);
    for (const auto &Parent : Changed)
      ++Revisions[Parent.getKey()];
    if (verifyModule(M, &errs()))
      report_fatal_error("MergeReg LTO replay produced invalid IR");
    TTICostSaved += *Saving;
    if (ShowProgress)
      errs() << "mergereg-progress: accepted " << Accepted.size()
             << " pairs after " << ScreenAttempts << " screens and "
             << CostTrials << " TTI trials, TTI cost saved "
             << static_cast<double>(*Saving) / CostUnit << '\n';
  }

public:
  unsigned IRAttempts = 0, CostTrials = 0;
  double ScreenMilliseconds = 0;
  int64_t TTICostSaved = 0;
  double savedCost() const { return static_cast<double>(TTICostSaved) / CostUnit; }
  unsigned ScreenAttempts = 0;
  unsigned ScreenRejected = 0, UnavailableScopes = 0, ConservativeMerges = 0;
  unsigned FailedRewrites = 0, RejectedBatches = 0, RemovedWrappers = 0;
  bool FailedToMeasure = false;
  RankedSelectors Accepted;

  explicit LTOMergeTrials(Module &M, unsigned AttemptLimit,
                          unsigned RegionMarginPercent, LTOCostWeights Weights,
                          unsigned PhiMarginEdgeThreshold, bool AlignCompleteBlocks)
      : M(M), AttemptLimit(AttemptLimit), RegionMarginPercent(RegionMarginPercent),
        Weights(Weights), PhiMarginEdgeThreshold(PhiMarginEdgeThreshold),
        AlignCompleteBlocks(AlignCompleteBlocks) {}

#ifdef MERGEREG_HAVE_REFERENCE_SEARCH
  Function *tryReferenceWholePair(const Function &Left, const Function &Right) {
    if (FailedToMeasure)
      return nullptr;
    LTOTrial Candidate{{Left.getName().str(), Right.getName().str()}, true, {}};
    if (!screenPair(Candidate))
      return nullptr;
    Function *Helper = nullptr;
    applyBatch({std::move(Candidate)}, true, &Helper);
    return Helper;
  }

  RankedSelectors rankReferenceBranches(unsigned &Replication) {
    if (!prepareTarget())
      return {};
    return referenceBranches(M, *Target, Replication);
  }
#endif

  bool canTry(StringRef Left, StringRef Right) const {
    auto A = currentID(Left), B = currentID(Right);
    return (!A || Attempts[*A] < AttemptLimit) &&
           (!B || Attempts[*B] < AttemptLimit) &&
           (!A || !B || !Tried.contains(regionPair(*A, *B)));
  }

  void tryRound(ArrayRef<LTOSelection> Pairs, unsigned BatchSize,
                bool RerankAfterAccept) {
    StringSet<> ChangedThisRound;
    while (!FailedToMeasure) {
      StringSet<> BatchParents;
      SmallVector<LTOTrial> Batch;
      for (const auto &[Left, Right] : Pairs) {
        StringRef A = selectionParent(Left), B = selectionParent(Right);
        if (ChangedThisRound.contains(A) || ChangedThisRound.contains(B) ||
            BatchParents.contains(A) || BatchParents.contains(B) ||
            !canTry(Left, Right))
          continue;
        auto IDs = regionPair(candidateID(Left), candidateID(Right));
        Tried.insert(IDs);
        ++Attempts[IDs.first];
        ++Attempts[IDs.second];
        LTOTrial Candidate{{Left, Right}, true, IDs};
        if (!screenPair(Candidate)) {
          if (FailedToMeasure)
            return;
          continue;
        }
        BatchParents.insert(A);
        BatchParents.insert(B);
        Batch.push_back(std::move(Candidate));
        if (Batch.size() == BatchSize)
          break;
      }
      if (Batch.empty())
        break;
      size_t FirstAccepted = Accepted.size();
      applyBatch(std::move(Batch), RerankAfterAccept);
      if (RerankAfterAccept && Accepted.size() != FirstAccepted)
        return;
      for (const auto &[Left, Right] : ArrayRef(Accepted).drop_front(FirstAccepted)) {
        ChangedThisRound.insert(selectionParent(Left));
        ChangedThisRound.insert(selectionParent(Right));
      }
    }
  }
};

class MergeRegFullLTO : public PassInfoMixin<MergeRegFullLTO> {
public:
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {
    if (!M.getTargetTriple().isOSBinFormatELF())
      return PreservedAnalyses::all();
    const char *ModeText = std::getenv("MERGEREG_LTO_MODE");
    StringRef Mode = ModeText ? ModeText : "apply";
    if (Mode != "rank" && Mode != "apply")
      report_fatal_error("MERGEREG_LTO_MODE must be rank or apply");
    const char *SearchText = std::getenv("MERGEREG_LTO_SEARCH");
    StringRef Search = SearchText ? SearchText : "current";
    const bool ReferenceWhole = Search == "reference" || Search == "hyfm";
    if (Search != "current" && !ReferenceWhole)
      report_fatal_error("MERGEREG_LTO_SEARCH must be current, reference or hyfm");
#ifndef MERGEREG_HAVE_REFERENCE_SEARCH
    if (ReferenceWhole)
      report_fatal_error("the reference search is available in the CMake LTO plugin");
#endif

    const unsigned BatchSize = readLTOLimit("MERGEREG_LTO_BATCH_SIZE", 32);
    const unsigned AttemptLimit =
        readLTOLimit("MERGEREG_LTO_ATTEMPTS_PER_CANDIDATE", 2);
    if (!BatchSize || !AttemptLimit)
      report_fatal_error("MergeReg LTO batch size and per-candidate attempts must be positive");

    constexpr StringLiteral PhaseNames[] = {"whole-functions", "branches",
                                            "any-region"};
    unsigned FirstPhase = 0;
    if (const char *Setting = std::getenv("MERGEREG_LTO_START_PHASE")) {
      auto It = llvm::find(ArrayRef(PhaseNames), StringRef(Setting));
      if (It == std::end(PhaseNames))
        report_fatal_error("MERGEREG_LTO_START_PHASE must be whole-functions, branches or any-region");
      FirstPhase = It - std::begin(PhaseNames);
    }
    unsigned EndPhase = std::size(PhaseNames);
    if (const char *Setting = std::getenv("MERGEREG_LTO_END_PHASE")) {
      auto It = llvm::find(ArrayRef(PhaseNames), StringRef(Setting));
      if (It == std::end(PhaseNames) ||
          static_cast<unsigned>(It - std::begin(PhaseNames)) < FirstPhase)
        report_fatal_error("MERGEREG_LTO_END_PHASE must name a phase at or after the start phase");
      EndPhase = It - std::begin(PhaseNames) + 1;
    }
    if (Search == "hyfm" && FirstPhase == 1 && EndPhase == 2)
      report_fatal_error("the hyfm search has no dedicated branch phase");
    const auto Start = std::chrono::steady_clock::now();
    size_t NumFunctions = 0, NumBlocks = 0;
    for (const Function &F : M) {
      NumFunctions += !F.isDeclaration();
      NumBlocks += F.size();
    }
    const unsigned RegionMargin = readLTOLimit("MERGEREG_LTO_REGION_MARGIN_PERCENT", 40);
    const LTOCostWeights Weights{
        readLTOLimit("MERGEREG_LTO_PHI_EDGE_COST", 3),
        readLTOLimit("MERGEREG_LTO_SELECT_COST", 0),
        readLTOLimit("MERGEREG_LTO_THUNK_COST", 10),
        readLTOLimit("MERGEREG_LTO_ARGUMENT_COST", 5)};
    const unsigned PhiMarginEdgeThreshold =
        readLTOLimit("MERGEREG_LTO_PHI_MARGIN_EDGE_THRESHOLD", 0);
    const bool AlignCompleteBlocks =
        readLTOLimit("MERGEREG_LTO_ALIGN_COMPLETE_BLOCKS", 0) != 0;
    LTOMergeTrials Trials(M, AttemptLimit, RegionMargin, Weights,
                          PhiMarginEdgeThreshold, AlignCompleteBlocks);
    auto CanTry = [&](StringRef Left, StringRef Right) {
      return Trials.canTry(Left, Right);
    };
    uint64_t TotalCandidates = 0, WholeFingerprintComparisons = 0;
    unsigned ReplicationProposals = 0;
    json::Array Phases;
    for (unsigned Phase = FirstPhase; Phase < EndPhase; ++Phase) {
      if (Phase == 1 && Search == "hyfm")
        continue;
      const unsigned FirstIR = Trials.IRAttempts, FirstCost = Trials.CostTrials;
      const unsigned FirstScreen = Trials.ScreenAttempts;
      const size_t FirstAccepted = Trials.Accepted.size();
      uint64_t Candidates = 0;
      unsigned Rounds = 0;
#ifdef MERGEREG_HAVE_REFERENCE_SEARCH
      if (ReferenceWhole && Phase == 0) {
        ++Rounds;
        mergereg_reference::wholeFunctions(M, [&](Function &Left, Function &Right) {
          ++Candidates;
          return Mode == "apply" ? Trials.tryReferenceWholePair(Left, Right)
                                 : nullptr;
        });
      } else
#endif
      for (;;) {
        RankedSelectors Pairs;
        if (Phase == 0)
          Pairs = rankWholeFunctions(M, AttemptLimit, WholeFingerprintComparisons,
                                     CanTry);
#ifdef MERGEREG_HAVE_REFERENCE_SEARCH
        else if (Phase == 1 && Search == "reference")
          Pairs = Trials.rankReferenceBranches(ReplicationProposals);
#endif
        else if (Error Err = rankRegions(
                     M, nulls(), &Pairs, true, RankProbeBudget,
                     Phase == 1 ? RegionSearch::Branches : RegionSearch::General,
                     RankLimit, RankAlignBudget, AttemptLimit, CanTry))
          logAllUnhandledErrors(std::move(Err), errs(), "mergereg-lto: ");
        ++Rounds;
        Candidates += Pairs.size();
        if (std::getenv("MERGEREG_LTO_PROGRESS"))
          errs() << "mergereg-progress: " << PhaseNames[Phase] << " round "
                 << Rounds << ", " << Pairs.size() << " ranked pairs\n";
        if (Mode != "apply" || Trials.FailedToMeasure || Pairs.empty())
          break;
        unsigned Screens = Trials.ScreenAttempts;
        Trials.tryRound(Pairs, BatchSize, Phase == 0);
        if (Trials.ScreenAttempts == Screens)
          break;
      }

      TotalCandidates += Candidates;
      Phases.push_back(json::Object{{"phase", PhaseNames[Phase]},
                                   {"rounds", Rounds},
                                   {"candidates", Candidates},
                                   {"ir_trials", Trials.IRAttempts - FirstIR},
                                   {"cost_trials", Trials.CostTrials - FirstCost},
                                   {"object_trials", 0},
                                   {"screen_trials", Trials.ScreenAttempts - FirstScreen},
                                   {"merges", Trials.Accepted.size() - FirstAccepted}});
    }

    const auto Milliseconds = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - Start)
                                  .count();
    json::Array Accepted;
    for (const auto &[Left, Right] : Trials.Accepted)
      Accepted.push_back(json::Object{{"left", Left}, {"right", Right}});
    json::Object Summary{{"mode", Mode},
                         {"search", Search},
                         {"size_gate", "tti"},
                         {"reference_replication_proposals", ReplicationProposals},
                         {"module", M.getModuleIdentifier()},
                         {"functions", NumFunctions},
                         {"basic_blocks", NumBlocks},
                         {"attempts_per_candidate", AttemptLimit},
                         {"whole_fingerprint_comparisons", WholeFingerprintComparisons},
                         {"candidates", TotalCandidates},
                         {"ir_trials", Trials.IRAttempts},
                         {"cost_trials", Trials.CostTrials},
                         {"tti_region_margin_percent", RegionMargin},
                         {"tti_phi_margin_edge_threshold", PhiMarginEdgeThreshold},
                         {"align_complete_blocks", AlignCompleteBlocks},
                         {"tti_weights", json::Object{{"phi_edge", Weights.PhiEdge},
                                                      {"select", Weights.Select},
                                                      {"thunk", Weights.Thunk},
                                                      {"argument", Weights.Argument}}},
                         {"tti_cost_saved", Trials.savedCost()},
                         {"object_trials", 0},
                         {"full_clones", 0},
                         {"full_clone_ms", 0},
                         {"full_codegen_ms", 0},
                         {"screen_ms", Trials.ScreenMilliseconds},
                         {"screen_trials", Trials.ScreenAttempts},
                         {"screen_rejected", Trials.ScreenRejected},
                         {"unavailable_scopes", Trials.UnavailableScopes},
                         {"conservative_merges", Trials.ConservativeMerges},
                         {"failed_rewrites", Trials.FailedRewrites},
                         {"rejected_batches", Trials.RejectedBatches},
                         {"removed_wrappers", Trials.RemovedWrappers},
                         {"milliseconds", Milliseconds},
                         {"merges", Trials.Accepted.size()},
                         {"committed", !Trials.Accepted.empty()},
                         {"accepted", std::move(Accepted)},
                         {"phases", std::move(Phases)}};
    errs() << "mergereg-lto: " << json::Value(std::move(Summary)) << '\n';
    return Trials.Accepted.empty() ? PreservedAnalyses::all()
                                   : PreservedAnalyses::none();
  }
};

void registerMergeRegFullLTO(PassBuilder &PB) {
  PB.registerFullLinkTimeOptimizationLastEPCallback(
      [](ModulePassManager &MPM, OptimizationLevel) {
        MPM.addPass(MergeRegFullLTO());
      });
}
