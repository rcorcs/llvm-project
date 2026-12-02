// Included after the merge engine so ranking can reuse its legality, block
// descriptors and alignment without touching its speculative rewrite.
enum class RankIndex { Off, Shingle, MinHash };
enum class FamilyScope { All, Windows, SameSize };

#ifndef MERGEREG_LTO_PLUGIN
cl::opt<RankIndex> RankMode(
    "rank-candidates", cl::init(RankIndex::Off),
    cl::desc("Emit read-only JSONL ranked region candidates"),
    cl::values(clEnumValN(RankIndex::Shingle, "shingle", "Shingle postings"),
               clEnumValN(RankIndex::MinHash, "minhash", "Banded MinHash")));
cl::opt<unsigned> RankMaxBlocks("rank-max-blocks", cl::init(8));
cl::opt<unsigned> RankPostingCap("rank-posting-cap", cl::init(64));
cl::opt<unsigned> RankProbeBudget("rank-probe-budget", cl::init(128));
cl::opt<unsigned> RankNeighbors("rank-neighbors", cl::init(8));
cl::opt<unsigned> RankAlignBudget("rank-align-budget", cl::init(128));
cl::opt<unsigned> RankLimit("rank-limit", cl::init(32));
cl::opt<bool>
    RankCostAware("rank-cost-aware",
                  cl::desc("Rank aligned pairs and alignment candidates with "
                           "boundary and latch costs"));
cl::opt<unsigned> RankFamilyCap(
    "rank-family-cap", cl::init(0),
    cl::desc(
        "Prefer at most this many variants per seed family before backfill "
        "(0 disables the cap)"));
cl::opt<FamilyScope> RankFamilyScope(
    "rank-family-scope", cl::init(FamilyScope::All),
    cl::desc("Pair types subject to the seed-family cap"),
    cl::values(clEnumValN(FamilyScope::All, "all", "All region shapes"),
               clEnumValN(FamilyScope::Windows, "windows",
                          "Pairs containing a generic CFG window"),
               clEnumValN(FamilyScope::SameSize, "same-size",
                          "Distinguish boundary sizes within a seed family")));
cl::opt<std::string> RankWatch(
    "rank-watch",
    cl::desc("JSON array of pairs to trace without affecting ranking"));
#else
constexpr RankIndex RankMode = RankIndex::Shingle;
constexpr unsigned RankMaxBlocks = 8;
constexpr unsigned RankPostingCap = 96;
constexpr unsigned RankProbeBudget = 256;
constexpr unsigned RankNeighbors = 16;
constexpr unsigned RankAlignBudget = 256;
constexpr unsigned RankLimit = 32;
constexpr bool RankCostAware = true;
constexpr unsigned RankFamilyCap = 0;
constexpr FamilyScope RankFamilyScope = FamilyScope::All;
const std::string RankWatch;
#endif

using RegionPair = std::pair<unsigned, unsigned>;
RegionPair regionPair(unsigned A, unsigned B) { return std::minmax(A, B); }

// Fixed 64-bit mixing keeps fingerprints repeatable and independent of pointer
// addresses. Equal types use IDs assigned in module traversal order.
uint64_t mixRankHash(uint64_t X) {
  X = (X ^ (X >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
  X = (X ^ (X >> 27)) * UINT64_C(0x94d049bb133111eb);
  return X ^ (X >> 31);
}

enum RegionShape { WholeFunction, SingleBlock, Structured, Window, NumShapes };

struct RankedRegion {
  Function *Parent;
  SmallVector<unsigned> Blocks;
  SmallVector<uint64_t> Shingles;
  SmallVector<uint64_t> Keys;
  SmallVector<unsigned> Groups;
  std::string Selector;
  unsigned BoundaryCost = 0;
  unsigned LiveOuts = 0;
  unsigned Payload = 0;
  unsigned Anchor;
  RegionShape Shape;
  bool Eligible;
};

struct RegionCatalog {
  ModuleSlotTracker Slots;
  DenseMap<BasicBlock *, unsigned> IDs;
  DenseMap<Type *, uint64_t> Types;
  SmallVector<Block> Blocks;
  SmallVector<bool> SelfLoops;
  std::vector<std::string> Names;
  std::vector<SmallVector<uint64_t>> Shingles;
  SmallVector<bool> PartialLegal, WholeLegal;
  StringMap<unsigned> BySelector;
  std::vector<RankedRegion> Regions;
  std::vector<SmallVector<unsigned>> Groups;

  explicit RegionCatalog(Module &M) : Slots(&M) {}

  uint64_t typeID(Type *T) {
    return Types.try_emplace(T, Types.size() + 1).first->second;
  }

  void addBlock(BasicBlock &BB) {
    IDs[&BB] = Blocks.size();
    Names.push_back(BB.hasName() ? BB.getName().str()
                                 : utostr(Slots.getLocalSlot(&BB)));
    const bool LegalBlock = !BB.hasAddressTaken() && !BB.isEHPad();
    auto Legal = [&](bool Whole) {
      return LegalBlock && llvm::all_of(BB, [&](const Instruction &I) {
               return isa<DbgInfoIntrinsic>(I) ||
                      supportedInstruction(I, Whole);
             });
    };
    PartialLegal.push_back(Legal(false));
    WholeLegal.push_back(Legal(true));
    Blocks.push_back(describe(BB));
    if (RankCostAware)
      SelfLoops.push_back(describeSelfLoop(Blocks.back()).has_value());
    auto &Features = Shingles.emplace_back();
    uint64_t Previous = 0;
    bool First = true;
    for (Instruction *I : Blocks.back().Code) {
      uint64_t Token = mixRankHash(I->getOpcode());
      Token = mixRankHash(Token ^ typeID(I->getType()));
      Token = mixRankHash(Token ^ I->getNumOperands());
      for (Value *Operand : I->operand_values())
        Token = mixRankHash(Token ^ typeID(Operand->getType()));
      if (!First)
        Features.push_back(mixRankHash(Previous ^ mixRankHash(Token)));
      Previous = Token;
      First = false;
    }
  }

  SmallVector<unsigned> blockIDs(ArrayRef<BasicBlock *> Members) const {
    SmallVector<unsigned> Ordered;
    for (BasicBlock *BB : Members)
      Ordered.push_back(IDs.lookup(BB));
    llvm::sort(Ordered);
    Ordered.erase(std::unique(Ordered.begin(), Ordered.end()), Ordered.end());
    return Ordered;
  }

  std::string selector(Function &F, ArrayRef<unsigned> Ordered) const {
    std::string Key = F.getName().str();
    for (auto [I, ID] : llvm::enumerate(Ordered)) {
      Key += I == 0 ? ':' : ',';
      Key += Names[ID];
    }
    return Key;
  }

  unsigned add(Function &F, ArrayRef<BasicBlock *> Members,
               RegionShape Shape = Structured) {
    const bool Whole = Shape == WholeFunction;
    assert(Whole || !Members.empty());
    if (!Whole && Members.size() == 1)
      Shape = SingleBlock;
    auto Ordered = blockIDs(Members);
    std::string Key = selector(F, Whole ? ArrayRef<unsigned>() : Ordered);
    auto [It, Added] = BySelector.try_emplace(Key, Regions.size());
    if (!Added) {
      auto &Existing = Regions[It->second];
      Existing.Shape = std::min(Existing.Shape, Shape);
      return It->second;
    }

    RankedRegion R{
        &F,    std::move(Ordered),  {}, {}, {}, std::move(Key), 0, 0, 0, 0,
        Shape, supportedFunction(F, Whole)};
    SmallPtrSet<BasicBlock *, 16> Selected(Members.begin(), Members.end());
    R.Anchor = R.Blocks.front();
    for (unsigned ID : R.Blocks) {
      if (!Whole && Blocks[ID].Code.size() > Blocks[R.Anchor].Code.size())
        R.Anchor = ID;
      const Block &B = Blocks[ID];
      R.Payload += B.Code.size();
      R.Eligible &= Whole ? WholeLegal[ID] : PartialLegal[ID];
      R.Shingles.append(Shingles[ID].begin(), Shingles[ID].end());
      if (!Whole) {
        for (BasicBlock *Pred : predecessors(B.Original))
          R.BoundaryCost += !Selected.contains(Pred);
        for (BasicBlock *Succ : successors(B.Original))
          R.BoundaryCost += !Selected.contains(Succ);
      }
    }
    if (RankCostAware && R.Eligible && !Whole)
      for (BasicBlock *BB : Members)
        for (Instruction &I : *BB)
          if (!isa<DbgInfoIntrinsic>(I) && !I.getType()->isVoidTy())
            R.LiveOuts += llvm::any_of(I.users(), [&](const User *U) {
              auto *UseI = dyn_cast<Instruction>(U);
              return UseI && !isa<DbgInfoIntrinsic>(UseI) &&
                     !Selected.contains(UseI->getParent());
            });
    llvm::sort(R.Shingles);
    Regions.push_back(std::move(R));
    return It->second;
  }

  void group(SmallVector<unsigned> Members) {
    llvm::sort(Members);
    Members.erase(std::unique(Members.begin(), Members.end()), Members.end());
    if (Members.size() < 2)
      return;
    for (unsigned ID : Members)
      Regions[ID].Groups.push_back(Groups.size());
    Groups.push_back(std::move(Members));
  }
};

using LoopVariants = std::array<SmallVector<unsigned>, 3>;

void addLoopRegions(Loop &L, RegionCatalog &C, LoopVariants &Variants,
                    bool Unbounded) {
  Function &F = *L.getHeader()->getParent();
  if (Unbounded || L.getNumBlocks() <= RankMaxBlocks) {
    SmallVector<BasicBlock *> Body(L.getBlocks());
    Variants[0].push_back(C.add(F, Body));
    if (BasicBlock *Preheader = L.getLoopPreheader();
        Preheader && (Unbounded || Body.size() < RankMaxBlocks)) {
      Body.push_back(Preheader);
      Variants[1].push_back(C.add(F, Body));
      if (BasicBlock *Guard = Preheader->getSinglePredecessor();
          Guard && !L.contains(Guard) && Guard != Preheader &&
          isa<CondBrInst>(Guard->getTerminator()) &&
          (Unbounded || Body.size() < RankMaxBlocks)) {
        Body.push_back(Guard);
        Variants[2].push_back(C.add(F, Body));
      }
    }
  }
  for (Loop *Sub : L)
    addLoopRegions(*Sub, C, Variants, Unbounded);
}

// Grow connected windows in both directions from each reachable block. The
// visits follow LLVM's edge order. Structured arms and loops use their own
// boundaries so the window cap cannot truncate an arm into a claimed match.
void addWindows(BasicBlock &Seed, const DominatorTree &DT, RegionCatalog &C) {
  for (bool Forward : {true, false}) {
    SmallVector<BasicBlock *> Members{&Seed};
    SmallPtrSet<BasicBlock *, 16> Seen{&Seed};
    for (unsigned I = 0; I < Members.size() && Members.size() < RankMaxBlocks;
         ++I) {
      auto Add = [&](BasicBlock *BB) {
        if (Members.size() < RankMaxBlocks && DT.isReachableFromEntry(BB) &&
            Seen.insert(BB).second) {
          Members.push_back(BB);
          C.add(*Seed.getParent(), Members, Window);
        }
      };
      if (Forward) {
        for (BasicBlock *BB : successors(Members[I]))
          Add(BB);
      } else {
        for (BasicBlock *BB : predecessors(Members[I]))
          Add(BB);
      }
    }
  }
}

// Grow windows along straight-line CFG chains. The whole chain and
// geometrically spaced prefixes avoid enumerating each possible endpoint.
void addLinearWindows(BasicBlock &Seed, RegionCatalog &C) {
  for (bool Forward : {true, false}) {
    SmallVector<BasicBlock *> Members{&Seed};
    SmallPtrSet<BasicBlock *, 16> Seen{&Seed};
    while (true) {
      BasicBlock *Last = Members.back();
      BasicBlock *Next = Forward ? Last->getSingleSuccessor()
                                 : Last->getSinglePredecessor();
      if (!Next || (Forward ? !Next->getSinglePredecessor()
                            : !Next->getSingleSuccessor()) ||
          !Seen.insert(Next).second)
        break;
      Members.push_back(Next);
      if (isPowerOf2_64(Members.size()))
        C.add(*Seed.getParent(), Members, Window);
    }
    if (Members.size() > 1 && !isPowerOf2_64(Members.size()))
      C.add(*Seed.getParent(), Members, Window);
  }
}

void addBranchRegions(BasicBlock &Branch, const DominatorTree &DT,
                      const PostDominatorTree &PDT, RegionCatalog &C,
                      unsigned MaxBlocks = RankMaxBlocks,
                      bool IncludeSubregions = false,
                      bool SampleNested = true) {
  if (!isa<CondBrInst, SwitchInst>(Branch.getTerminator()))
    return;
  BasicBlock *Join = nullptr;
  if (auto *Node = PDT.getNode(&Branch))
    if (auto *Dominator = Node->getIDom())
      Join = Dominator->getBlock();
  SmallVector<unsigned> Starts, Arms;
  SmallVector<SmallVector<unsigned>> Sides;
  auto Collect = [&](BasicBlock *Start, BasicBlock *Exit) {
    SmallVector<BasicBlock *> Body{Start};
    SmallPtrSet<BasicBlock *, 16> Seen{Start};
    for (unsigned I = 0; I < Body.size() && Body.size() <= MaxBlocks; ++I)
      for (BasicBlock *BB : successors(Body[I]))
        if (BB != Exit && BB != &Branch && DT.dominates(Start, BB) &&
            Seen.insert(BB).second) {
          Body.push_back(BB);
          if (Body.size() > MaxBlocks)
            break;
        }
    return Body;
  };
  for (BasicBlock *Start : successors(&Branch)) {
    if (Start == &Branch || Start == Join)
      continue;
    Starts.push_back(C.add(*Start->getParent(), {Start}));
    auto Body = Collect(Start, Join);
    if (Body.size() <= MaxBlocks)
      Arms.push_back(C.add(*Start->getParent(), Body));
    if (!IncludeSubregions)
      continue;

    SmallVector<unsigned> Side{Starts.back()};
    if (Body.size() <= MaxBlocks && Body.size() > 1)
      Side.push_back(Arms.back());
    // Sample nested regions whose exit post-dominates their members.
    if (SampleNested) {
      for (BasicBlock *Seed : ArrayRef(Body).drop_front().take_front(4)) {
        auto *Node = PDT.getNode(Seed);
        auto *IDom = Node ? Node->getIDom() : nullptr;
        BasicBlock *Exit = IDom ? IDom->getBlock() : nullptr;
        if (!Exit)
          continue;
        auto Nested = Collect(Seed, Exit);
        if (Nested.size() <= MaxBlocks && llvm::all_of(Nested, [&](BasicBlock *BB) {
              return PDT.dominates(Exit, BB);
            }))
          Side.push_back(C.add(*Start->getParent(), Nested));
      }
    }
    Sides.push_back(std::move(Side));
  }
  if (IncludeSubregions) {
    if (Sides.size() == 2)
      for (unsigned A : Sides[0])
        for (unsigned B : Sides[1])
          C.group({A, B});
    return;
  }
  C.group(std::move(Starts));
  C.group(std::move(Arms));
}

enum class RegionSearch { All, Branches, General };

void enumerateRegions(Module &M, RegionCatalog &C, bool GrowWindows,
                      RegionSearch Search, bool Unbounded) {
  unsigned MaxBlocks = Unbounded ? std::numeric_limits<unsigned>::max()
                                 : RankMaxBlocks;
  for (Function &F : M) {
    if (F.isDeclaration() ||
        ((Unbounded || Search == RegionSearch::Branches) &&
         !supportedFunction(F, false)))
      continue;
    C.Slots.incorporateFunction(F);
    SmallVector<BasicBlock *> All;
    for (BasicBlock &BB : F) {
      C.addBlock(BB);
      All.push_back(&BB);
    }
    if (Search != RegionSearch::Branches)
      C.add(F, All, WholeFunction);

    DominatorTree DT(F);
    PostDominatorTree PDT(F);
    if (Search == RegionSearch::Branches) {
      for (BasicBlock *BB : All)
        if (DT.isReachableFromEntry(BB) && isa<CondBrInst>(BB->getTerminator()))
          addBranchRegions(*BB, DT, PDT, C, Unbounded ? MaxBlocks : 32, true,
                           !Unbounded);
      continue;
    }
    LoopInfo LI(DT);
    for (BasicBlock *BB : All)
      if (DT.isReachableFromEntry(BB)) {
        C.add(F, {BB});
        if (Unbounded)
          addLinearWindows(*BB, C);
        else if (GrowWindows)
          addWindows(*BB, DT, C);
        addBranchRegions(*BB, DT, PDT, C, MaxBlocks);
      }
    LoopVariants Variants;
    for (Loop *L : LI)
      addLoopRegions(*L, C, Variants, Unbounded);
    for (auto &Group : Variants)
      C.group(std::move(Group));
  }
}

void buildRankKeys(RankedRegion &R) {
  SmallVector<uint64_t> Distinct(R.Shingles);
  Distinct.erase(std::unique(Distinct.begin(), Distinct.end()), Distinct.end());
  if (RankMode == RankIndex::Shingle || Distinct.empty()) {
    R.Keys = std::move(Distinct);
    return;
  }

  constexpr size_t Bands = 32, Rows = 2;
  std::array<uint64_t, Bands * Rows> Signature;
  Signature.fill(std::numeric_limits<uint64_t>::max());
  for (uint64_t Feature : Distinct)
    for (auto [I, Minimum] : llvm::enumerate(Signature))
      Minimum = std::min(Minimum, mixRankHash(Feature ^ mixRankHash(I + 1)));
  for (size_t B = 0; B < Bands; ++B) {
    uint64_t Key = mixRankHash(B);
    for (size_t I = 0; I < Rows; ++I)
      Key = mixRankHash(Key ^ Signature[B * Rows + I]);
    R.Keys.push_back(Key);
  }
  llvm::sort(R.Keys);
}

bool orderedOverlap(ArrayRef<unsigned> A, ArrayRef<unsigned> B) {
  auto I = A.begin(), J = B.begin();
  while (I != A.end() && J != B.end()) {
    if (*I == *J)
      return true;
    if (*I < *J)
      ++I;
    else
      ++J;
  }
  return false;
}

struct RankPair {
  RegionPair IDs;
  int64_t Preliminary;
  unsigned Shared = 0, Runs = 0, OperandChoices = 0, Latches = 0;
  int64_t Score = 0;
};

unsigned shingleOverlap(ArrayRef<uint64_t> A, ArrayRef<uint64_t> B) {
  if (A.size() > B.size())
    std::swap(A, B);
  if (A.empty())
    return 0;

  unsigned Overlap = 0;
  auto I = A.begin(), J = B.begin();
  // A whole function can have many more shingles than a block. Use
  // binary searches for the distinct keys in the shorter signature.
  if (B.size() / A.size() >= 8) {
    while (I != A.end() && J != B.end()) {
      auto End = std::upper_bound(I, A.end(), *I);
      auto [First, Last] = std::equal_range(J, B.end(), *I);
      Overlap += std::min(End - I, Last - First);
      I = End;
      J = Last;
    }
    return Overlap;
  }
  while (I != A.end() && J != B.end()) {
    if (*I == *J) {
      ++Overlap;
      ++I;
      ++J;
    } else if (*I < *J) {
      ++I;
    } else {
      ++J;
    }
  }
  return Overlap;
}

int64_t prelimScore(const RankedRegion &A, const RankedRegion &B,
                    const RegionCatalog *Catalog = nullptr) {
  unsigned Overlap = shingleOverlap(A.Shingles, B.Shingles);
  size_t Smaller = std::min(A.Shingles.size(), B.Shingles.size());
  size_t Larger = std::max(A.Shingles.size(), B.Shingles.size());
  int64_t Coverage =
      Smaller ? 96 * Overlap / Smaller + 64 * Overlap / Larger : 0;
  int64_t Boundary = int64_t(A.BoundaryCost) + B.BoundaryCost;
  if (!Catalog)
    return 4 * int64_t(Overlap) + Coverage - Boundary;

  bool Latch =
      ShareLoopLatch && Catalog->SelfLoops[A.Anchor] &&
      Catalog->SelfLoops[B.Anchor] &&
      compatibleLoopPair(Catalog->Blocks[A.Anchor], Catalog->Blocks[B.Anchor])
          .has_value();
  int64_t LiveOuts = int64_t(A.LiveOuts) + B.LiveOuts;
  return 4 * int64_t(std::min(Overlap, 48u)) + 2 * Coverage - 4 * Boundary -
         4 * LiveOuts + (Latch ? 56 : 0);
}

unsigned pairLane(const RankPair &Pair, const RegionCatalog &C) {
  const auto &A = C.Regions[Pair.IDs.first], &B = C.Regions[Pair.IDs.second];
  if (A.Shape == WholeFunction || B.Shape == WholeFunction)
    return A.Shape == B.Shape ? 0 : 1;
  RegionShape Shape = std::max(A.Shape, B.Shape);
  return 2 + 2 * (Shape - SingleBlock) + (A.Parent != B.Parent);
}

bool byPreliminary(const RankPair &A, const RankPair &B) {
  return A.Preliminary != B.Preliminary ? A.Preliminary > B.Preliminary
                                        : A.IDs < B.IDs;
}

// Anchor a partial region at its largest payload block. Whole functions have
// their own family even when their entry block is also a partial-region seed.
using SeedFamily = std::pair<uint64_t, uint64_t>;

SeedFamily seedFamily(const RankPair &Pair, const RegionCatalog &C) {
  auto Anchor = [&](unsigned ID) {
    const auto &R = C.Regions[ID];
    uint64_t Boundary = R.Shape == WholeFunction ? 0
                        : RankFamilyScope == FamilyScope::SameSize
                            ? R.Blocks.size()
                            : 1;
    return (uint64_t(R.Anchor) << 32) | Boundary;
  };
  return std::minmax(Anchor(Pair.IDs.first), Anchor(Pair.IDs.second));
}

// Round-robin selection gives each pair type room in the budget. Defer extra
// variants of a selected family and use them only if slots remain.
SmallVector<RankPair> diversePrefix(ArrayRef<RankPair> Sorted,
                                    const RegionCatalog &C, size_t Limit,
                                    unsigned FamilyCap = 0) {
  constexpr unsigned NumLanes = 8;
  std::array<SmallVector<size_t>, NumLanes> Lanes;
  SmallVector<unsigned, NumLanes> LaneOrder;
  for (auto [I, Pair] : llvm::enumerate(Sorted)) {
    unsigned Lane = pairLane(Pair, C);
    if (Lanes[Lane].empty())
      LaneOrder.push_back(Lane);
    Lanes[Lane].push_back(I);
  }

  SmallVector<RankPair> Result;
  SmallVector<size_t> Deferred;
  DenseMap<SeedFamily, unsigned> Families;
  std::array<size_t, NumLanes> Next{};
  Limit = std::min(Limit, Sorted.size());
  while (!LaneOrder.empty() && Result.size() < Limit) {
    for (unsigned Lane : LaneOrder) {
      while (Next[Lane] < Lanes[Lane].size()) {
        size_t I = Lanes[Lane][Next[Lane]++];
        const RankPair &Pair = Sorted[I];
        if (FamilyCap && (RankFamilyScope != FamilyScope::Windows ||
                          C.Regions[Pair.IDs.first].Shape == Window ||
                          C.Regions[Pair.IDs.second].Shape == Window)) {
          unsigned &Count = Families[seedFamily(Pair, C)];
          if (Count >= FamilyCap) {
            Deferred.push_back(I);
            continue;
          }
          ++Count;
        }
        Result.push_back(Pair);
        break;
      }
      if (Result.size() == Limit)
        break;
    }
    llvm::erase_if(LaneOrder, [&](unsigned Lane) {
      return Next[Lane] == Lanes[Lane].size();
    });
  }
  for (size_t I : ArrayRef(Deferred).take_front(Limit - Result.size()))
    Result.push_back(Sorted[I]);
  return Result;
}

bool scoreAlignment(RankPair &Pair, const RegionCatalog &C) {
  const auto &A = C.Regions[Pair.IDs.first], &B = C.Regions[Pair.IDs.second];
  SmallVector<Block> LeftBlocks, RightBlocks;
  for (unsigned ID : A.Blocks)
    LeftBlocks.push_back(C.Blocks[ID]);
  for (unsigned ID : B.Blocks)
    RightBlocks.push_back(C.Blocks[ID]);
  auto Pairs = pairBlocks(LeftBlocks, RightBlocks);
  if (Pairs.empty())
    return false;

  DenseMap<const Value *, const Value *> Aligned;
  for (const Pairing &P : Pairs)
    for (const Run &R : P.Runs)
      for (size_t I = 0; I < R.Count; ++I)
        Aligned[LeftBlocks[P.A].Code[R.Left + I]] =
            RightBlocks[P.B].Code[R.Right + I];

  for (const Pairing &P : Pairs) {
    Pair.Latches += P.Loops.has_value();
    Pair.Runs += P.Runs.size();
    for (const Run &R : P.Runs) {
      Pair.Shared += R.Count;
      for (size_t I = 0; I < R.Count; ++I) {
        Instruction *L = LeftBlocks[P.A].Code[R.Left + I];
        Instruction *V = RightBlocks[P.B].Code[R.Right + I];
        for (unsigned Op = 0; Op < L->getNumOperands(); ++Op) {
          Value *X = L->getOperand(Op), *Y = V->getOperand(Op);
          const auto *XA = dyn_cast<Argument>(X);
          const auto *YA = dyn_cast<Argument>(Y);
          Pair.OperandChoices += X != Y && Aligned.lookup(X) != Y &&
                                 !(XA && YA && A.Parent != B.Parent &&
                                   XA->getArgNo() == YA->getArgNo());
        }
      }
    }
  }
  Pair.Score = 4 * int64_t(Pair.Shared) - 2 * int64_t(Pair.OperandChoices) -
               3 * int64_t(Pair.Runs) + 8 * int64_t(Pair.Latches) -
               int64_t(A.BoundaryCost + B.BoundaryCost) -
               (A.Parent != B.Parent ? 8 : 0);
  if (RankCostAware) {
    int64_t Larger = std::max(A.Payload, B.Payload);
    int64_t Coverage = Larger ? (160 * int64_t(Pair.Shared)) / Larger : 0;
    Pair.Score = 4 * int64_t(std::min(Pair.Shared, 48u)) + Coverage -
                 3 * int64_t(Pair.OperandChoices) - 4 * int64_t(Pair.Runs) +
                 24 * int64_t(Pair.Latches) -
                 3 * (int64_t(A.BoundaryCost) + B.BoundaryCost) -
                 4 * (int64_t(A.LiveOuts) + B.LiveOuts) -
                 (A.Parent != B.Parent ? 8 : 0);
  }
  return true;
}

struct WatchedPair {
  std::string Name, Left, Right;
  std::optional<unsigned> A, B;
};

std::optional<unsigned> watchedRegion(Module &M, const RegionCatalog &C,
                                      StringRef Selection) {
  auto R = resolve(M, Selection);
  if (!R) {
    consumeError(R.takeError());
    return std::nullopt;
  }
  auto Key = C.selector(*R->Parent, C.blockIDs(R->Blocks));
  auto It = C.BySelector.find(Key);
  if (It == C.BySelector.end())
    return std::nullopt;
  return It->second;
}

Expected<std::vector<WatchedPair>> readRankWatch(Module &M,
                                                 const RegionCatalog &C) {
  std::vector<WatchedPair> Watch;
  if (RankWatch.empty())
    return Watch;
  auto Buffer = MemoryBuffer::getFile(RankWatch);
  if (!Buffer)
    return errorCodeToError(Buffer.getError());
  auto Input = json::parse((*Buffer)->getBuffer());
  if (!Input)
    return Input.takeError();
  const auto *Array = Input->getAsArray();
  if (!Array)
    return failure("expected a JSON array in --rank-watch");
  for (const auto &Entry : *Array) {
    const auto *Obj = Entry.getAsObject();
    if (!Obj)
      return failure("expected a JSON object in --rank-watch");
    auto ID = Obj->getString("id"), Left = Obj->getString("left"),
         Right = Obj->getString("right");
    if (!ID || !Left || !Right)
      return failure("each rank watch item needs string id, left and right");
    Watch.push_back({ID->str(), Left->str(), Right->str(),
                     watchedRegion(M, C, *Left), watchedRegion(M, C, *Right)});
  }
  return Watch;
}

bool hasSharedKey(const RankedRegion &A, const RankedRegion &B) {
  return llvm::any_of(A.Keys, [&](uint64_t Key) {
    return std::binary_search(B.Keys.begin(), B.Keys.end(), Key);
  });
}

using RankedSelectors = SmallVector<std::pair<std::string, std::string>>;

Error rankRegions(Module &M, raw_ostream &Out,
                  RankedSelectors *Selections = nullptr,
                  bool GrowWindows = true,
                  unsigned ProbeBudget = RankProbeBudget,
                  RegionSearch Search = RegionSearch::All,
                  unsigned Limit = RankLimit,
                  unsigned AlignBudget = RankAlignBudget,
                  unsigned Attempts = 0,
                  function_ref<bool(StringRef, StringRef)> CanTry = nullptr) {
  if (!RankMaxBlocks || !RankPostingCap || !ProbeBudget || !RankNeighbors ||
      !AlignBudget || !Limit || Limit > AlignBudget)
    return failure("rank limits must be positive and rank-limit must not "
                   "exceed rank-align-budget");

  RegionCatalog C(M);
  enumerateRegions(M, C, GrowWindows, Search, Attempts != 0);
  auto Watch = readRankWatch(M, C);
  if (!Watch)
    return Watch.takeError();

  using Postings = DenseMap<uint64_t, SmallVector<unsigned>>;
  std::array<Postings, NumShapes> Index;
  unsigned Eligible = 0;
  for (auto [ID, R] : llvm::enumerate(C.Regions)) {
    if (!R.Eligible)
      continue;
    ++Eligible;
    if (Search == RegionSearch::Branches)
      continue;
    buildRankKeys(R);
    for (uint64_t Key : R.Keys)
      Index[R.Shape][Key].push_back(ID);
  }

  DenseSet<RegionPair> Observed, Retrieved;
  for (const auto &W : *Watch)
    if (W.A && W.B)
      Observed.insert(regionPair(*W.A, *W.B));
  DenseMap<RegionPair, int64_t> Shortlist;
  uint64_t Probes = 0, Saturated = 0;
  for (auto [IndexID, Query] : llvm::enumerate(C.Regions)) {
    if (!Query.Eligible)
      continue;
    unsigned ID = IndexID;
    SmallDenseSet<unsigned, 32> Seen;
    SmallVector<RankPair> Neighbors;
    unsigned Remaining = ProbeBudget;
    auto Probe = [&](ArrayRef<unsigned> Posting, unsigned Quota) {
      Saturated += Posting.size() > RankPostingCap;
      unsigned Count = std::min({unsigned(Posting.size()),
                                 unsigned(RankPostingCap), Remaining, Quota});
      Remaining -= Count;
      Probes += Count;
      auto Start = llvm::lower_bound(Posting, ID);
      for (unsigned I = 0; I < Count; ++I) {
        if (Start == Posting.end())
          Start = Posting.begin();
        unsigned Other = *Start++;
        const auto &R = C.Regions[Other];
        if (Other == ID || !R.Eligible || !Seen.insert(Other).second ||
            (Search == RegionSearch::General && Query.Shape == WholeFunction &&
             R.Shape == WholeFunction) ||
            (Query.Parent == R.Parent &&
             orderedOverlap(Query.Blocks, R.Blocks)) ||
            (CanTry && !CanTry(Query.Selector, R.Selector)))
          continue;
        RegionPair Pair = regionPair(ID, Other);
        if (Observed.contains(Pair))
          Retrieved.insert(Pair);
        Neighbors.push_back({Pair, prelimScore(Query, R)});
      }
    };
    unsigned LocalBudget =
        Search == RegionSearch::Branches ? ProbeBudget : ProbeBudget / 4;
    for (unsigned Group : Query.Groups) {
      unsigned Used = ProbeBudget - Remaining;
      if (Used >= LocalBudget)
        break;
      Probe(C.Groups[Group], LocalBudget - Used);
    }

    // The same-shape bucket gets the first half of the remaining visits.
    // Other shapes share the rest so mixed and unequal-sized pairs can enter.
    std::array<SmallVector<ArrayRef<unsigned>>, NumShapes> Buckets;
    for (unsigned Shape = 0;
         Search != RegionSearch::Branches && Shape < NumShapes; ++Shape) {
      for (uint64_t Key : Query.Keys) {
        auto It = Index[Shape].find(Key);
        if (It != Index[Shape].end())
          Buckets[Shape].push_back(It->second);
      }
      llvm::stable_sort(Buckets[Shape],
                        [](auto A, auto B) { return A.size() < B.size(); });
    }
    auto ProbeShape = [&](unsigned Shape, unsigned Budget) {
      unsigned Floor = Remaining - Budget;
      for (ArrayRef<unsigned> Posting : Buckets[Shape]) {
        if (Remaining == Floor)
          break;
        Probe(Posting, Remaining - Floor);
      }
    };
    unsigned OtherShapes = 0;
    for (unsigned Shape = 0; Shape < NumShapes; ++Shape)
      OtherShapes += Shape != Query.Shape && !Buckets[Shape].empty();
    ProbeShape(Query.Shape, OtherShapes ? (Remaining + 1) / 2 : Remaining);
    for (unsigned Shape = 0; Shape < NumShapes; ++Shape)
      if (Shape != Query.Shape && !Buckets[Shape].empty()) {
        ProbeShape(Shape, Remaining / OtherShapes);
        --OtherShapes;
      }

    llvm::sort(Neighbors, byPreliminary);
    for (const auto &P : diversePrefix(
             Neighbors, C, Attempts ? Attempts : unsigned(RankNeighbors),
             RankFamilyCap))
      Shortlist.try_emplace(P.IDs, P.Preliminary);
  }

  SmallVector<RankPair> ToAlign;
  for (auto [IDs, Score] : Shortlist) {
    if (RankCostAware)
      Score = prelimScore(C.Regions[IDs.first], C.Regions[IDs.second], &C);
    ToAlign.push_back({IDs, Score});
  }
  llvm::sort(ToAlign, byPreliminary);
  if (!Attempts)
    ToAlign = diversePrefix(ToAlign, C, AlignBudget, RankFamilyCap);
  DenseSet<RegionPair> Aligned;
  SmallVector<RankPair> Ranked;
  for (auto &P : ToAlign) {
    Aligned.insert(P.IDs);
    if (Attempts) {
      // The rewrite itself aligns these pairs. Avoid aligning every region
      // twice before checking the current per-candidate attempt budget.
      P.Score = P.Preliminary;
      Ranked.push_back(P);
    } else if (scoreAlignment(P, C))
      Ranked.push_back(P);
  }
  llvm::sort(Ranked, [](const RankPair &A, const RankPair &B) {
    return std::tie(A.Score, A.Preliminary) != std::tie(B.Score, B.Preliminary)
               ? std::tie(A.Score, A.Preliminary) >
                     std::tie(B.Score, B.Preliminary)
               : A.IDs < B.IDs;
  });

  Ranked = diversePrefix(Ranked, C, Ranked.size());

  if (Selections) {
    for (const auto &P : Ranked)
      Selections->emplace_back(C.Regions[P.IDs.first].Selector,
                               C.Regions[P.IDs.second].Selector);
    return Error::success();
  }

  auto Emit = [&](json::Object Record) {
    Out << json::Value(std::move(Record)) << '\n';
  };
  Emit(json::Object{{"kind", "summary"},
                    {"regions", C.Regions.size()},
                    {"eligible", Eligible},
                    {"probes", Probes},
                    {"capped_postings", Saturated},
                    {"shortlist", Shortlist.size()},
                    {"aligned", ToAlign.size()},
                    {"ranked", Ranked.size()},
                    {"reported", std::min<size_t>(Ranked.size(), Limit)}});

  DenseMap<RegionPair, unsigned> Ranks;
  for (auto [I, P] : llvm::enumerate(Ranked)) {
    Ranks[P.IDs] = I + 1;
    if (I >= Limit)
      continue;
    Emit(json::Object{{"kind", "candidate"},
                      {"rank", I + 1},
                      {"left", C.Regions[P.IDs.first].Selector},
                      {"right", C.Regions[P.IDs.second].Selector},
                      {"score", P.Score},
                      {"preliminary", P.Preliminary},
                      {"shared", P.Shared},
                      {"runs", P.Runs},
                      {"operand_choices", P.OperandChoices},
                      {"latches", P.Latches}});
  }

  for (const auto &W : *Watch) {
    unsigned Rank = 0;
    StringRef Stage = "boundary-miss";
    if (W.A && W.B) {
      const auto &A = C.Regions[*W.A], &B = C.Regions[*W.B];
      RegionPair Pair = regionPair(*W.A, *W.B);
      Rank = Ranks.lookup(Pair);
      if (!A.Eligible || !B.Eligible ||
          (A.Parent == B.Parent && orderedOverlap(A.Blocks, B.Blocks)))
        Stage = "ineligible";
      else if (Rank)
        Stage = Rank <= RankLimit ? "found" : "below-output-limit";
      else if (Aligned.contains(Pair))
        Stage = "no-alignment";
      else if (Shortlist.count(Pair))
        Stage = "alignment-budget";
      else if (Retrieved.contains(Pair))
        Stage = "neighbor-budget";
      else if (orderedOverlap(A.Groups, B.Groups) || hasSharedKey(A, B))
        Stage = "probe-budget";
      else
        Stage = "index-miss";
    }
    Emit(json::Object{{"kind", "watch"},
                      {"id", W.Name},
                      {"left", W.Left},
                      {"right", W.Right},
                      {"left_enumerated", W.A.has_value()},
                      {"right_enumerated", W.B.has_value()},
                      {"stage", Stage},
                      {"rank", Rank}});
  }
  return Error::success();
}
