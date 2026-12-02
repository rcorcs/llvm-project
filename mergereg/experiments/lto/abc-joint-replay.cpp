// Archive-driven comparison, using the production pair lowerer and AArch64
// emitter.
#define MERGEREG_LTO_PLUGIN
#include "../../MergeReg.cpp"

namespace {
#include "abc-joint-emitter.inc"

using Names = SmallVector<std::string>;

struct PairStep {
  std::string Left;
  std::string Right;
  bool Fuse;
  int64_t After;
  std::string Helper;
};

json::Array stepsJSON(ArrayRef<PairStep> Steps) {
  json::Array Result;
  for (const auto &Step : Steps)
    Result.emplace_back(json::Object{{"left", Step.Left},
                                     {"right", Step.Right},
                                     {"fuse", Step.Fuse},
                                     {"text", Step.After},
                                     {"helper", Step.Helper}});
  return Result;
}

void cleanJointWrappers(Module &M, ArrayRef<StringRef> Functions) {
  SmallVector<LTOTrial> Wrappers;
  for (size_t I = 1; I < Functions.size(); ++I)
    Wrappers.push_back(
        {{Functions.front().str(), Functions[I].str()}, true, {}});
  removeLocalWrappers(M, Wrappers);
}

Expected<std::string> applyPair(Module &M, const std::string &Left,
                                const std::string &Right, bool Fuse) {
  StringSet<> Existing;
  for (const auto &F : M)
    if (F.getName().starts_with("mergereg.shared"))
      Existing.insert(F.getName());
  auto Changed = merge(M, Left, Right, false, Fuse);
  if (!Changed)
    return Changed.takeError();
  if (!*Changed)
    return std::string();
  removeLocalWrappers(M, {{{Left, Right}, Fuse, {}}});
  if (verifyModule(M))
    return failure("invalid pairwise rewrite");
  for (const auto &F : M)
    if (F.getName().starts_with("mergereg.shared") &&
        !Existing.contains(F.getName()))
      return F.getName().str();
  return failure("missing pairwise helper");
}

struct PairwiseReplay {
  TargetMachine &Target;
  int64_t Best;
  SmallVector<PairStep> BestPath;
  unsigned Trials = 0;
  unsigned Rewrites = 0;

  void visit(const Module &Current, ArrayRef<std::string> Active,
             int64_t Before, SmallVectorImpl<PairStep> &Path) {
    for (size_t I = 0; I < Active.size(); ++I)
      for (size_t J = 0; J < Active.size(); ++J) {
        if (I == J)
          continue;
        for (bool Fuse : {true, false}) {
          ++Trials;
          auto Candidate = CloneModule(Current);
          auto New = applyPair(*Candidate, Active[I], Active[J], Fuse);
          if (!New) {
            consumeError(New.takeError());
            continue;
          }
          if (New->empty())
            continue;
          ++Rewrites;
          auto After = objectSize(*Candidate, Target);
          if (!After) {
            consumeError(After.takeError());
            continue;
          }
          if (*After >= Before)
            continue;
          Path.push_back({Active[I], Active[J], Fuse, *After, *New});
          if (*After < Best) {
            Best = *After;
            BestPath.assign(Path.begin(), Path.end());
          }
          Names Rest;
          for (size_t K = 0; K < Active.size(); ++K)
            if (K != I && K != J)
              Rest.push_back(Active[K]);
          Rest.push_back(std::move(*New));
          visit(*Candidate, Rest, *After, Path);
          Path.pop_back();
          // Match the established policy: consider the conservative lowering
          // only when CFG sharing fails to rewrite or pass this same gate.
          break;
        }
      }
  }
};

// The usual screen defers callers with COMDATs to the full-module gate. For
// exhaustive replay, preserve the selected callers' complete COMDAT groups
// in a projection so we can still use a common scope for every ordering.
std::unique_ptr<Module> projectComdatScope(Module &Stock,
                                           ArrayRef<StringRef> Functions) {
  SmallPtrSet<const GlobalValue *, 32> Definitions;
  for (StringRef Name : Functions) {
    auto *F = Stock.getFunction(Name);
    if (!F || F->isDeclaration())
      return nullptr;
    Definitions.insert(F);
    if (F->hasLocalLinkage() && !F->hasAddressTaken())
      for (User *U : F->users())
        if (auto *Call = dyn_cast<CallInst>(U);
            Call && Call->getCalledFunction() == F && supportedCall(*Call))
          Definitions.insert(Call->getFunction());
  }
  SmallPtrSet<const Comdat *, 8> Comdats;
  for (const GlobalValue *GV : Definitions)
    if (auto *C = cast<GlobalObject>(GV)->getComdat())
      Comdats.insert(C);
  if (Comdats.empty())
    return nullptr;
  for (const GlobalObject &GO : Stock.global_objects())
    if (Comdats.contains(GO.getComdat()))
      Definitions.insert(&GO);

  ValueToValueMapTy Map;
  auto Scope = CloneModule(Stock, Map, [&](const GlobalValue *GV) {
    return Definitions.contains(GV);
  });
  for (Function &F : llvm::make_early_inc_range(*Scope))
    if (F.isDeclaration() && F.use_empty())
      F.eraseFromParent();
  for (GlobalVariable &G : llvm::make_early_inc_range(Scope->globals()))
    if (G.isDeclaration() && G.use_empty())
      G.eraseFromParent();
  return Scope;
}

json::Object measureJoint(Module &Stock, TargetMachine &Target,
                          ArrayRef<StringRef> Functions, int64_t Baseline) {
  auto Candidate = CloneModule(Stock);
  auto Joint = mergeJoint(*Candidate, Functions);
  if (!Joint)
    return json::Object{{"joint_status", "unsupported"},
                        {"joint_reason", toString(Joint.takeError())}};
  if (!*Joint)
    return json::Object{{"joint_status", "no-alignment"}};
  cleanJointWrappers(*Candidate, Functions);
  if (verifyModule(*Candidate, &errs()))
    return json::Object{{"joint_status", "invalid-rewrite"}};
  auto Text = emitObjectSize(*Candidate, Target);
  if (!Text)
    return json::Object{{"joint_status", "size-error"},
                        {"joint_reason", toString(Text.takeError())}};
  return json::Object{
      {"joint_status", *Text < Baseline ? "accepted" : "size-rejected"},
      {"joint_text", *Text}};
}
} // namespace

int main(int Argc, char **Argv) {
  InitLLVM Init(Argc, Argv);
  if (Argc != 4)
    report_fatal_error(
        "usage: abc-joint-replay STOCK.bc GROUPS.json scoped|full|ir");
  StringRef Mode = Argv[3];
  if (Mode != "scoped" && Mode != "full" && Mode != "ir")
    report_fatal_error("unknown replay mode");
  InitializeAllTargetInfos();
  InitializeAllTargets();
  InitializeAllTargetMCs();
  InitializeAllAsmParsers();
  InitializeAllAsmPrinters();
  ExitOnError Check;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto Stock = parseIRFile(Argv[1], Diagnostic, Context);
  if (!Stock) {
    Diagnostic.print(Argv[0], errs());
    return 1;
  }
  auto Buffer = Check(errorOrToExpected(MemoryBuffer::getFile(Argv[2])));
  auto Input = Check(json::parse(Buffer->getBuffer()));
  const auto *Groups = Input.getAsArray();
  if (!Groups)
    report_fatal_error("expected a JSON array of groups");
  auto Target = Check(ltoSizeTarget(*Stock));
  const bool Full = Mode == "full";
  int64_t FullBaseline = Full ? Check(objectSize(*Stock, *Target)) : 0;
  for (const auto &Row : *Groups) {
    const auto *Group = Row.getAsObject();
    if (!Group || !Group->getInteger("id") || !Group->getArray("functions"))
      report_fatal_error("expected an ID and function names for each group");
    auto ID = *Group->getInteger("id");
    Names Owned;
    SmallVector<StringRef> Functions;
    json::Array NamesJSON;
    for (const auto &Name : *Group->getArray("functions")) {
      auto FunctionName = Name.getAsString();
      if (!FunctionName || FunctionName->contains(':') ||
          llvm::is_contained(Functions, *FunctionName))
        report_fatal_error("expected distinct whole-function names");
      Functions.push_back(*FunctionName);
      Owned.push_back(Functions.back().str());
      NamesJSON.emplace_back(Functions.back());
    }
    if (Functions.size() < 3 || Functions.size() > MaxGroup)
      report_fatal_error("expected a triplet or quartet");
    if (Mode == "ir") {
      if (!Check(mergeJoint(*Stock, Functions)) ||
          verifyModule(*Stock, &errs()))
        report_fatal_error("could not emit valid joint IR");
      Stock->print(outs(), nullptr);
      return 0;
    }
    json::Object Result;
    std::string Key;
    auto Scope =
        Full ? nullptr : cloneTrialFunctions(*Stock, Functions, true, Key);
    bool Projected = false;
    if (!Full && (!Scope || verifyModule(*Scope))) {
      Scope = projectComdatScope(*Stock, Functions);
      Projected = true;
    }
    if (!Full && (!Scope || verifyModule(*Scope))) {
      Result["status"] = "scope-unavailable";
    } else {
      auto &Base = Full ? *Stock : *Scope;
      int64_t Baseline = Full ? FullBaseline : Check(objectSize(Base, *Target));
      Result = measureJoint(Base, *Target, Functions, Baseline);
      Result["baseline_text"] = Baseline;
      if (Projected)
        Result["scope_projection"] = "comdat";
      if (Full) {
        // Verify the winning scoped order against the full object gate.
        auto Candidate = CloneModule(Base);
        int64_t Best = Baseline;
        SmallVector<PairStep> Accepted;
        StringMap<std::string> Renamed;
        const auto *Requested = Group->getArray("pair_path");
        if (!Requested)
          report_fatal_error("full replay requires a scoped pair_path");
        Result["pair_steps_requested"] =
            static_cast<int64_t>(Requested->size());
        for (const auto &RawStep : *Requested) {
          const auto &Step = *RawStep.getAsObject();
          auto Left = Step.getString("left")->str();
          auto Right = Step.getString("right")->str();
          // The full module can have different uniqued symbol suffixes.
          if (auto It = Renamed.find(Left); It != Renamed.end())
            Left = It->second;
          if (auto It = Renamed.find(Right); It != Renamed.end())
            Right = It->second;
          auto Name =
              applyPair(*Candidate, Left, Right, *Step.getBoolean("fuse"));
          if (!Name) {
            Result["pair_stop"] = toString(Name.takeError());
            break;
          }
          if (Name->empty()) {
            Result["pair_stop"] = "no-alignment";
            break;
          }
          int64_t Text = Check(objectSize(*Candidate, *Target));
          if (Text >= Best) {
            Result["pair_stop"] = "size-rejected";
            break;
          }
          Best = Text;
          Renamed[*Step.getString("helper")] = *Name;
          Accepted.push_back(
              {Left, Right, *Step.getBoolean("fuse"), Text, *Name});
        }
        Result["pair_text"] = Best;
        Result["pair_path"] = stepsJSON(Accepted);
      } else {
        PairwiseReplay Pair{*Target, Baseline, {}};
        SmallVector<PairStep> Path;
        Pair.visit(Base, Owned, Baseline, Path);
        Result["pair_text"] = Pair.Best;
        Result["pair_path"] = stepsJSON(Pair.BestPath);
        Result["pair_trials"] = Pair.Trials;
        Result["pair_rewrites"] = Pair.Rewrites;
      }
    }
    Result["id"] = ID;
    Result["functions"] = std::move(NamesJSON);
    outs() << json::Value(std::move(Result)) << '\n';
    outs().flush();
  }
}
