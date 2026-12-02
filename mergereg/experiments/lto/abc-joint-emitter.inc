// Experimental whole-function lowering for the archived ABC groups.
constexpr unsigned MaxGroup = 4;
using Column = std::array<Instruction *, MaxGroup>;
using BlockMembers = std::array<const Block *, MaxGroup>;

unsigned participants(const Column &C) {
  unsigned Mask = 0;
  for (unsigned I = 0; I < MaxGroup; ++I)
    if (C[I])
      Mask |= 1U << I;
  return Mask;
}

// One block per variant. A gap leaves that variant inactive in the column.
struct JointBlock {
  BlockMembers Members{};
  SmallVector<Column> Columns;

  Block profile() const {
    Block Result{nullptr, {}, {}};
    for (const auto &C : Columns)
      Result.Code.push_back(
          *llvm::find_if(C, [](auto *I) { return I != nullptr; }));
    return Result;
  }

  void add(const Block &B, unsigned Variant, ArrayRef<Run> Runs) {
    SmallVector<Column> Next;
    size_t Left = 0, Right = 0;
    auto AddPrivate = [&] {
      Column C{};
      C[Variant] = B.Code[Right++];
      Next.push_back(C);
    };
    for (const Run &R : Runs) {
      while (Left < R.Left)
        Next.push_back(Columns[Left++]);
      while (Right < R.Right)
        AddPrivate();
      for (size_t I = 0; I < R.Count; ++I) {
        Column C = Columns[Left++];
        C[Variant] = B.Code[Right++];
        Next.push_back(C);
      }
    }
    while (Left < Columns.size())
      Next.push_back(Columns[Left++]);
    while (Right < B.Code.size())
      AddPrivate();
    Columns = std::move(Next);
    Members[Variant] = &B;
  }
};

SmallVector<JointBlock>
alignJointBlocks(ArrayRef<SmallVector<Block>> Variants) {
  SmallVector<JointBlock> Result;
  SmallPtrSet<const Block *, 32> Used;
  for (auto [Seed, Blocks] : llvm::enumerate(Variants))
    for (const Block &B : Blocks) {
      if (!Used.insert(&B).second)
        continue;
      JointBlock Group;
      Group.add(B, Seed, {});
      for (unsigned Variant = Seed + 1; Variant < Variants.size(); ++Variant) {
        Block Profile = Group.profile();
        const Block *Best = nullptr;
        size_t Score = 0;
        SmallVector<Run> BestRuns;
        for (const Block &Other : Variants[Variant]) {
          if (Used.contains(&Other))
            continue;
          auto Runs = align(Profile, Other);
          size_t Matched = 0;
          for (const Run &R : Runs)
            Matched += R.Count;
          if (Matched > Score) {
            Score = Matched;
            Best = &Other;
            BestRuns = std::move(Runs);
          }
        }
        if (Best) {
          Used.insert(Best);
          Group.add(*Best, Variant, BestRuns);
        }
      }
      Result.push_back(std::move(Group));
    }
  return Result;
}

class JointEmitter {
  using Builders = std::array<BasicBlock *, MaxGroup>;
  using Values = DenseMap<const Value *, Value *>;
  using Choices = SmallVector<std::pair<unsigned, Value *>>;
  using Destinations = SmallVector<std::pair<unsigned, BasicBlock *>>;

  ArrayRef<Function *> Sources;
  Function &Helper;
  Argument *Tag = Helper.getArg(0);
  BasicBlock *Entry = BasicBlock::Create(Helper.getContext(), "entry", &Helper);
  DenseMap<const BasicBlock *, BasicBlock *> Entries;
  DenseMap<const Argument *, Argument *> Arguments;
  DenseMap<const Instruction *, AllocaInst *> Slots;

  BasicBlock *block(const Twine &Name) {
    return BasicBlock::Create(Helper.getContext(), Name, &Helper);
  }

  AllocaInst *slot(const Instruction *I) {
    auto *&Slot = Slots[I];
    if (!Slot)
      Slot = IRBuilder<>(Entry, Entry->begin())
                 .CreateAlloca(I->getType(), nullptr, "value.slot");
    return Slot;
  }

  Value *read(Value *V, const Values &Local, IRBuilder<> &B) {
    if (auto *Mapped = Local.lookup(V))
      return Mapped;
    if (auto *Arg = dyn_cast<Argument>(V))
      return Arguments.lookup(Arg);
    if (auto *I = dyn_cast<Instruction>(V))
      return B.CreateLoad(I->getType(), slot(I));
    return V;
  }

  void define(const Instruction *Old, Value *New, Values &Local,
              IRBuilder<> &B) {
    if (Old->use_empty())
      return;
    Local[Old] = New;
    B.CreateStore(New, slot(Old));
  }

  Value *choose(ArrayRef<std::pair<unsigned, Value *>> Inputs, IRBuilder<> &B) {
    // Use the most frequent value as the default and coalesce equal choices.
    SmallVector<std::pair<Value *, SmallVector<unsigned>>> Unique;
    for (auto [Variant, V] : Inputs) {
      auto It = llvm::find_if(
          Unique, [&](const auto &Choice) { return Choice.first == V; });
      if (It == Unique.end())
        Unique.push_back({V, {Variant}});
      else
        It->second.push_back(Variant);
    }
    auto Default = llvm::max_element(Unique, [](const auto &L, const auto &R) {
      return L.second.size() < R.second.size();
    });
    Value *Result = Default->first;
    for (auto It = Unique.begin(); It != Unique.end(); ++It) {
      if (It == Default)
        continue;
      Value *Matches = B.getFalse();
      for (unsigned Variant : It->second)
        Matches = B.CreateOr(Matches, B.CreateICmpEQ(Tag, B.getInt8(Variant)));
      Result = B.CreateSelect(Matches, It->first, Result, "joint.operand");
    }
    return Result;
  }

  void dispatch(const Destinations &Targets, IRBuilder<> &B) {
    BasicBlock *Default = Targets.front().second;
    if (llvm::all_of(Targets,
                     [&](const auto &T) { return T.second == Default; })) {
      B.CreateBr(Default);
      return;
    }
    auto *Switch = B.CreateSwitch(Tag, Default, Targets.size() - 1);
    for (auto [Variant, Target] : llvm::drop_begin(Targets))
      if (Target != Default)
        Switch->addCase(B.getInt8(Variant), Target);
  }

  void emitColumn(const Column &C, Values &Local, IRBuilder<> &B) {
    auto *Original = *llvm::find_if(C, [](auto *I) { return I != nullptr; });
    auto *New = Original->clone();
    New->dropUnknownNonDebugMetadata();
    New->setDebugLoc({});
    for (unsigned Operand = 0; Operand < Original->getNumOperands();
         ++Operand) {
      Choices Inputs;
      for (auto [Variant, I] : llvm::enumerate(C))
        if (I)
          Inputs.push_back({Variant, read(I->getOperand(Operand), Local, B)});
      New->setOperand(Operand, choose(Inputs, B));
    }
    if (auto *Call = dyn_cast<CallInst>(New); Call && Call->isTailCall())
      Call->setTailCallKind(CallInst::TCK_None);
    B.Insert(New, Original->getName());
    for (auto *I : C)
      if (I)
        define(I, New, Local, B);
  }

  BasicBlock *edge(BasicBlock &From, BasicBlock &To) {
    // Copy original PHI inputs in parallel on the actual variant edge.
    auto *Destination = Entries.lookup(&To);
    if (To.phis().empty())
      return Destination;
    auto *Edge = block("joint.phi.edge");
    IRBuilder<> B(Edge);
    SmallVector<std::pair<AllocaInst *, Value *>> Transfers;
    for (PHINode &Phi : To.phis())
      if (!Phi.use_empty())
        Transfers.emplace_back(
            slot(&Phi), read(Phi.getIncomingValueForBlock(&From), Values{}, B));
    for (auto [Slot, V] : Transfers)
      B.CreateStore(V, Slot);
    B.CreateBr(Destination);
    return Edge;
  }

  void terminate(BasicBlock &Old, BasicBlock *New) {
    IRBuilder<> B(New);
    Instruction *Original = Old.getTerminator();
    Instruction *Term = Original->clone();
    Term->setDebugLoc({});
    Term->dropUnknownNonDebugMetadata();
    for (auto [I, Op] : llvm::enumerate(Original->operand_values()))
      if (auto *Target = dyn_cast<BasicBlock>(Op))
        Term->setOperand(I, edge(Old, *Target));
      else
        Term->setOperand(I, read(Op, Values{}, B));
    B.Insert(Term);
  }

  bool finishTogether(const JointBlock &Group, unsigned Mask,
                      const Values &Local, IRBuilder<> &B) {
    SmallVector<std::pair<unsigned, Instruction *>> Terms;
    for (auto [Variant, Member] : llvm::enumerate(Group.Members))
      if ((Mask & (1U << Variant)) && Member)
        Terms.emplace_back(Variant, Member->Original->getTerminator());
    auto Opcode = Terms.front().second->getOpcode();
    if (!llvm::all_of(Terms, [&](const auto &T) {
          return T.second->getOpcode() == Opcode;
        }))
      return false;
    if (Opcode == Instruction::Ret) {
      Choices Results;
      for (auto [Variant, Term] : Terms)
        if (auto *Result = cast<ReturnInst>(Term)->getReturnValue())
          Results.emplace_back(Variant, read(Result, Local, B));
      if (Results.empty())
        B.CreateRetVoid();
      else
        B.CreateRet(choose(Results, B));
      return true;
    }
    if (Opcode == Instruction::Unreachable) {
      B.CreateUnreachable();
      return true;
    }
    if (!isa<CondBrInst, UncondBrInst>(Terms.front().second))
      return false;
    unsigned Count = Terms.front().second->getNumSuccessors();
    if (!llvm::all_of(Terms, [&](const auto &T) {
          return T.second->getNumSuccessors() == Count;
        }))
      return false;
    SmallVector<BasicBlock *, 2> Targets;
    for (unsigned I = 0; I < Count; ++I) {
      auto *Target = Entries.lookup(Terms.front().second->getSuccessor(I));
      if (!llvm::all_of(Terms, [&](const auto &T) {
            auto *Succ = T.second->getSuccessor(I);
            return Succ->phis().empty() && Entries.lookup(Succ) == Target;
          }))
        return false;
      Targets.push_back(Target);
    }
    if (Count == 1) {
      B.CreateBr(Targets.front());
    } else {
      Choices Conditions;
      for (auto [Variant, Term] : Terms)
        Conditions.emplace_back(
            Variant, read(cast<CondBrInst>(Term)->getCondition(), Local, B));
      B.CreateCondBr(choose(Conditions, B), Targets[0], Targets[1]);
    }
    return true;
  }

  bool wholeBlock(const JointBlock &Group) {
    return !Group.Columns.empty() &&
           llvm::all_of(Group.Columns,
                        [&](const Column &C) {
                          return participants(C) ==
                                 participants(Group.Columns.front());
                        }) &&
           llvm::count_if(Group.Members, [](const auto *Member) {
             return Member;
           }) == llvm::count_if(Group.Columns.front(), [](const auto *I) {
             return I;
           });
  }

  void emitBlock(const JointBlock &Group) {
    Builders Current{};
    for (auto [Variant, B] : llvm::enumerate(Group.Members))
      if (B)
        Current[Variant] = Entries.lookup(B->Original);
    ArrayRef<Column> Columns = Group.Columns;
    while (!Columns.empty()) {
      const unsigned Mask = participants(Columns.front());
      size_t Length = 1;
      while (Length < Columns.size() && participants(Columns[Length]) == Mask)
        ++Length;
      SmallVector<unsigned> Active;
      for (unsigned I = 0; I < Sources.size(); ++I)
        if (Mask & (1U << I))
          Active.push_back(I);
      auto *Shared = Current[Active.front()];
      if (!llvm::all_of(Active,
                        [&](unsigned I) { return Current[I] == Shared; })) {
        Shared = block("joint.shared");
        for (unsigned I : Active)
          IRBuilder<>(Current[I]).CreateBr(Shared);
      }
      IRBuilder<> B(Shared);
      Values Local;
      for (const Column &C : Columns.take_front(Length))
        emitColumn(C, Local, B);
      Columns = Columns.drop_front(Length);
      // The tag is constant for the invocation. Dispatch only among variants
      // that entered this run, and keep other variants on their current paths.
      if (Active.size() == 1)
        continue;
      if (Columns.empty() && finishTogether(Group, Mask, Local, B)) {
        for (unsigned I : Active)
          Current[I] = nullptr;
        continue;
      }
      Destinations Targets;
      for (unsigned I : Active) {
        Current[I] = block("joint.cont");
        Targets.emplace_back(I, Current[I]);
      }
      dispatch(Targets, B);
    }
    for (auto [Variant, B] : llvm::enumerate(Group.Members))
      if (B && Current[Variant])
        terminate(*B->Original, Current[Variant]);
  }

public:
  JointEmitter(ArrayRef<Function *> Sources, Function &Helper,
               ArrayRef<SmallVector<unsigned>> Parameters)
      : Sources(Sources), Helper(Helper) {
    for (auto [Variant, F] : llvm::enumerate(Sources))
      for (Argument &Arg : F->args())
        Arguments[&Arg] = Helper.getArg(Parameters[Variant][Arg.getArgNo()]);
  }

  void generate(ArrayRef<JointBlock> Groups) {
    // Allocate all destinations first so backedges and shared successors can
    // refer to the final entry blocks while emitting each aligned group.
    for (const auto &Group : Groups) {
      BasicBlock *Shared = wholeBlock(Group) ? block("joint.block") : nullptr;
      for (const auto *B : Group.Members)
        if (B)
          Entries[B->Original] =
              Shared ? Shared : block(B->Original->getName());
    }
    Destinations Starts;
    for (auto [Variant, F] : llvm::enumerate(Sources))
      Starts.emplace_back(Variant, Entries.lookup(&F->getEntryBlock()));
    IRBuilder<> B(Entry);
    dispatch(Starts, B);
    for (const auto &Group : Groups)
      emitBlock(Group);
  }
};

Expected<bool> mergeJoint(Module &M, ArrayRef<StringRef> Names) {
  SmallVector<Function *> Functions;
  SmallVector<SmallVector<Block>> Variants;
  SmallVector<Attribute> Attributes;
  for (StringRef Name : Names) {
    auto R = resolve(M, Name);
    if (!R)
      return R.takeError();
    Function *F = R->Parent;
    stripDebugInfo(*F);
    if (Error Err = checkRegion(*R))
      return std::move(Err);
    if (Functions.empty()) {
      Attributes = codegenAttributes(*F);
    } else if (F->getReturnType() != Functions.front()->getReturnType() ||
               codegenAttributes(*F) != Attributes) {
      return failure("joint prototype requires a common return type and "
                     "codegen attributes");
    }
    Functions.push_back(F);
    Variants.push_back(describe(*F));
  }
  auto Groups = alignJointBlocks(Variants);
  if (!llvm::any_of(Groups, [](const JointBlock &G) {
        return llvm::any_of(G.Columns, [](const Column &C) {
          unsigned Mask = participants(C);
          return (Mask & (Mask - 1)) != 0;
        });
      }))
    return false;

  SmallVector<Type *> Types{Type::getInt8Ty(M.getContext())};
  SmallVector<SmallVector<unsigned>> Parameters;
  for (Function *F : Functions) {
    SmallDenseSet<unsigned, 8> Used;
    auto &Map = Parameters.emplace_back();
    for (Argument &A : F->args()) {
      auto Match = [&](unsigned I) {
        return I < Types.size() && Types[I] == A.getType() && !Used.contains(I);
      };
      unsigned Index = A.getArgNo() + 1;
      if (!Match(Index)) {
        Index = 1;
        while (Index < Types.size() && !Match(Index))
          ++Index;
      }
      if (Index == Types.size())
        Types.push_back(A.getType());
      Used.insert(Index);
      Map.push_back(Index);
    }
  }
  auto *Helper = Function::Create(
      FunctionType::get(Functions.front()->getReturnType(), Types, false),
      GlobalValue::InternalLinkage, "mergereg.joint", M);
  for (Attribute Attr : Attributes)
    Helper->addFnAttr(Attr);
  JointEmitter(Functions, *Helper, Parameters).generate(Groups);
  if (verifyFunction(*Helper, &errs()))
    return failure("invalid joint helper");

  for (auto [Variant, F] : llvm::enumerate(Functions)) {
    auto Linkage = F->getLinkage();
    F->deleteBody();
    F->setLinkage(Linkage);
    IRBuilder<> B(BasicBlock::Create(M.getContext(), "entry", F));
    SmallVector<Value *> Args{B.getInt8(Variant)};
    for (Type *Ty : ArrayRef(Types).drop_front())
      Args.push_back(PoisonValue::get(Ty));
    for (Argument &Arg : F->args())
      Args[Parameters[Variant][Arg.getArgNo()]] = &Arg;
    auto *Call = B.CreateCall(Helper, Args);
    Call->setTailCallKind(CallInst::TCK_Tail);
    if (F->getReturnType()->isVoidTy())
      B.CreateRetVoid();
    else
      B.CreateRet(Call);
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
  simplify(*Helper, FAM);
  dropUnusedSelector(*Helper, FAM);
  return true;
}
