// Diagnostic replay of archived selectors through the standalone LTO engine.
#define MERGEREG_LTO_PLUGIN
#include "../../MergeReg.cpp"
#include <map>

namespace {
using PairKey = std::pair<std::string, std::string>;

PairKey pairKey(StringRef Left, StringRef Right) {
  if (Left > Right)
    std::swap(Left, Right);
  return {Left.str(), Right.str()};
}

std::string checkPair(Module &M, StringRef Left, StringRef Right) {
  auto A = resolve(M, Left);
  if (!A)
    return toString(A.takeError());
  auto B = resolve(M, Right);
  if (!B)
    return toString(B.takeError());
  if (Error E = checkRegion(*A))
    return toString(std::move(E));
  if (Error E = checkRegion(*B))
    return toString(std::move(E));
  if (codegenAttributes(*A->Parent) != codegenAttributes(*B->Parent))
    return "different target, floating-point or frame attributes";
  return {};
}

json::Array legalityDetails(Module &M, StringRef Selection) {
  json::Array Details;
  Function *F = M.getFunction(selectionParent(Selection));
  if (!F || F->isDeclaration())
    return Details;
  if (supportedFunction(*F)) {
    for (Instruction &I : instructions(*F))
      if (auto *Call = dyn_cast<CallInst>(&I);
          Call && !supportedInstruction(I, true))
        if (Function *Callee = Call->getCalledFunction();
            Callee && Callee->isIntrinsic()) {
          Details.push_back(Callee->getName());
          break;
        }
    return Details;
  }

  if (F->isVarArg())
    Details.push_back("variadic ABI");
  if (F->getCallingConv() != CallingConv::C &&
      !(F->getCallingConv() == CallingConv::Fast && F->hasLocalLinkage()))
    Details.push_back("calling convention");
  Module ProbeModule("attribute-probe", M.getContext());
  ProbeModule.setDataLayout(M.getDataLayout());
  auto *Probe =
      Function::Create(FunctionType::get(F->getReturnType(),
                                         F->getFunctionType()->params(), false),
                       GlobalValue::ExternalLinkage, "probe", ProbeModule);
  if (!supportedFunction(*Probe))
    return Details;
  for (Attribute Attr : F->getAttributes().getFnAttrs()) {
    Probe->addFnAttr(Attr);
    if (!supportedFunction(*Probe))
      Details.push_back(Attr.getAsString());
    Probe->setAttributes(AttributeList());
  }
  for (const Argument &Arg : F->args())
    for (Attribute Attr : F->getAttributes().getParamAttrs(Arg.getArgNo())) {
      Probe->addParamAttr(Arg.getArgNo(), Attr);
      if (!supportedFunction(*Probe))
        Details.push_back(Attr.getAsString());
      Probe->setAttributes(AttributeList());
    }
  return Details;
}

json::Object replay(Module &M, LTOTrial Candidate, StringRef Mode,
                    TargetMachine &Target, std::optional<int64_t> &FullBefore,
                    StringMap<int64_t> &LocalBefore) {
  std::string Scope;
  const bool Full = Mode == "full";
  const bool Measure = Mode != "rewrite";
  auto Trial =
      Full ? CloneModule(M) : cloneTrialFunctions(M, Candidate.Pair, Scope);
  if (!Trial || verifyModule(*Trial))
    return json::Object{{"result", "screen-scope-unavailable"}};

  auto Cached = LocalBefore.find(Scope);
  auto BeforeIR = Measure && !Full && Cached == LocalBefore.end()
                      ? CloneModule(*Trial)
                      : nullptr;
  auto [Left, Right] = Candidate.Pair;
  auto Changed = merge(*Trial, Left, Right, false, Candidate.FuseCFG);
  if (!Changed)
    return json::Object{{"result", "rewrite-error"},
                        {"reason", toString(Changed.takeError())}};
  if (!*Changed)
    return json::Object{{"result", "no-alignment"}};
  removeLocalWrappers(*Trial, {Candidate});
  if (verifyModule(*Trial))
    return json::Object{{"result", "rewrite-error"},
                        {"reason", "invalid module after wrapper cleanup"}};
  if (!Measure)
    return json::Object{{"result", "rewritten"}};

  if (Full && !FullBefore) {
    auto Size = objectSize(M, Target);
    if (!Size)
      return json::Object{{"result", "measurement-error"},
                          {"reason", toString(Size.takeError())}};
    FullBefore = *Size;
  }
  if (BeforeIR) {
    auto Size = emitObjectSize(*BeforeIR, Target);
    if (!Size)
      return json::Object{{"result", "measurement-error"},
                          {"reason", toString(Size.takeError())}};
    Cached = LocalBefore.try_emplace(Scope, *Size).first;
  }
  auto After = emitObjectSize(*Trial, Target);
  if (!After)
    return json::Object{{"result", "measurement-error"},
                        {"reason", toString(After.takeError())}};
  int64_t Before = Full ? *FullBefore : Cached->second;
  return json::Object{{"result", *After < Before ? "smaller" : "size-rejected"},
                      {"before", Before},
                      {"after", *After},
                      {"saved", Before - *After}};
}
} // namespace

int main(int argc, char **argv) {
  InitLLVM Init(argc, argv);
  if (argc != 4) {
    errs() << "usage: abc-gap-audit STOCK.bc CANDIDATES.json "
              "inventory|ranking|branches|rewrite|local|full\n";
    return 2;
  }
  StringRef Mode = argv[3];
  if (Mode != "inventory" && Mode != "ranking" && Mode != "branches" &&
      Mode != "rewrite" && Mode != "local" && Mode != "full")
    return 2;
  InitializeAllTargetInfos();
  InitializeAllTargets();
  InitializeAllTargetMCs();
  InitializeAllAsmParsers();
  InitializeAllAsmPrinters();
  ExitOnError Check;
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto M = parseIRFile(argv[1], Diagnostic, Context);
  if (!M) {
    Diagnostic.print(argv[0], errs());
    return 1;
  }
  auto Input = Check(errorOrToExpected(MemoryBuffer::getFile(argv[2])));
  auto Parsed = Check(json::parse(Input->getBuffer()));
  auto *Rows = Parsed.getAsArray();
  if (!Rows)
    return 2;
  if (Mode == "branches") {
    RankedSelectors Pairs;
    Check(rankRegions(*M, nulls(), &Pairs, true, RankProbeBudget,
                      RegionSearch::Branches, RankLimit, RankAlignBudget, 2));
    StringMap<unsigned> RankedByParent;
    for (const auto &[Left, Right] : Pairs)
      if (selectionParent(Left) == selectionParent(Right))
        ++RankedByParent[selectionParent(Left)];
    for (const auto &Row : *Rows) {
      auto *Item = Row.getAsObject();
      auto Name = Item ? Item->getString("parent") : std::nullopt;
      if (!Name)
        return 2;
      const Function *F = M->getFunction(*Name);
      outs() << json::Value(json::Object{
                    {"parent", *Name},
                    {"stock_definition", F && !F->isDeclaration()},
                    {"initial_branch_proposals", RankedByParent.lookup(*Name)}})
             << '\n';
    }
    return 0;
  }

  auto Target = Check(ltoSizeTarget(*M));
  std::optional<int64_t> FullBefore;
  StringMap<int64_t> LocalBefore;
  std::map<PairKey, unsigned> Ranks;
  RankedSelectors Ranked;
  if (Mode == "inventory" || Mode == "ranking") {
    uint64_t Comparisons = 0;
    Ranked = rankWholeFunctions(*M, 2, Comparisons,
                                [](StringRef, StringRef) { return true; });
    if (Mode == "ranking") {
      for (const auto &[Left, Right] : Ranked)
        outs() << json::Value(json::Object{{"left", Left}, {"right", Right}})
               << '\n';
      return 0;
    }
    for (auto [I, Pair] : llvm::enumerate(Ranked))
      Ranks.try_emplace(pairKey(Pair.first, Pair.second), I + 1);
    errs() << "Ranked " << Ranked.size() << " pairs in " << Comparisons
           << " fingerprint comparisons\n";
  }

  for (const auto &Row : *Rows) {
    auto *Item = Row.getAsObject();
    if (!Item)
      return 2;
    auto ID = Item->getInteger("id");
    auto Left = Item->getString("left"), Right = Item->getString("right");
    if (!ID || !Left || !Right)
      return 2;
    json::Object Result{{"id", *ID}, {"left", *Left}, {"right", *Right}};
    auto Failure = checkPair(*M, *Left, *Right);
    if (!Failure.empty()) {
      Result["result"] = "ineligible";
      Result["reason"] = Failure;
      if (Mode == "inventory") {
        Result["left_details"] = legalityDetails(*M, *Left);
        Result["right_details"] = legalityDetails(*M, *Right);
      }
    } else if (Mode == "inventory") {
      auto It = Ranks.find(pairKey(*Left, *Right));
      unsigned Rank = It == Ranks.end() ? 0 : It->second;
      Result["result"] = Rank ? "initially-ranked" : "not-in-initial-ranking";
      if (Rank) {
        Result["rank"] = Rank;
        Result["rank_left"] = Ranked[Rank - 1].first;
        Result["rank_right"] = Ranked[Rank - 1].second;
      }
    } else {
      bool Fuse = Item->getBoolean("fuse_cfg").value_or(true);
      LTOTrial Candidate{{Left->str(), Right->str()}, Fuse, {}};
      auto First =
          replay(*M, Candidate, Mode, *Target, FullBefore, LocalBefore);
      auto FirstResult = First.getString("result");
      bool Retry = FirstResult != "smaller" && FirstResult != "rewritten";
      Result["first"] = std::move(First);
      Result["first_fuse_cfg"] = Fuse;
      if (Mode != "full" && Retry) {
        Candidate.FuseCFG = !Fuse;
        Result["fallback"] =
            replay(*M, Candidate, Mode, *Target, FullBefore, LocalBefore);
      }
    }
    outs() << json::Value(std::move(Result)) << '\n';
    outs().flush();
  }
}
