#include "llvm/ADT/ArrayRef.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/SandboxIR/Context.h"
#include "llvm/SandboxIR/Function.h"
#include "llvm/SandboxIR/Instruction.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include <array>
#include <chrono>
#include <memory>
#include <optional>
#include <sys/resource.h>

using namespace llvm;

namespace {
enum Mode { Clone, Sandbox };
enum Decision { Reject, Accept, Measure };
cl::opt<std::string> Input(cl::Positional, cl::Required);
cl::opt<Mode>
    Strategy("mode", cl::init(Sandbox),
             cl::values(clEnumValN(Clone, "clone", "Clone the module"),
                        clEnumValN(Sandbox, "sandbox", "Track edits")));
cl::opt<Decision>
    Choice("decision", cl::init(Reject),
           cl::values(clEnumValN(Reject, "reject", "Discard"),
                      clEnumValN(Accept, "accept", "Keep"),
                      clEnumValN(Measure, "size", "Keep if smaller")));
cl::opt<bool> Codegen("codegen",
                      cl::desc("Emit original and candidate objects"));
cl::opt<unsigned> Trials("trials", cl::init(1));
cl::opt<std::string> Output("output");
cl::opt<std::string> CandidateOutput("candidate-output");

void require(bool Condition, StringRef Message) {
  if (!Condition)
    report_fatal_error(Message);
}

struct Arm {
  BinaryOperator *Add;
  std::array<CallInst *, 6> Calls;
};

Arm readArm(BasicBlock &BB, Function &F, Function &Step, StringRef Finish) {
  require(BB.size() == 9 && isa<UncondBrInst>(BB.getTerminator()),
          "expected a branch_arms example arm");
  auto I = BB.begin();
  Arm A{dyn_cast<BinaryOperator>(&*I++), {}};
  require(A.Add && A.Add->getOpcode() == Instruction::Add &&
              A.Add->getOperand(0) == F.getArg(0) &&
              isa<ConstantInt>(A.Add->getOperand(1)),
          "expected an independent integer add");
  for (CallInst *&Call : A.Calls) {
    Call = dyn_cast<CallInst>(&*I++);
    require(Call && Call->getCalledFunction() == &Step &&
                Call->arg_size() == 1 && !Call->hasOperandBundles() &&
                !Call->hasMetadata() && !Call->isMustTailCall(),
            "expected a simple step call");
  }
  auto *FinishCall = dyn_cast<CallInst>(&*I);
  require(FinishCall && FinishCall->getCalledFunction() &&
              FinishCall->getCalledFunction()->getName() == Finish,
          "expected the example's variant-specific finish call");
  require(A.Calls.front()->getArgOperand(0) == A.Add, "unexpected step input");
  for (CallInst *Call : ArrayRef(A.Calls).drop_front())
    require(isa<ConstantInt>(Call->getArgOperand(0)),
            "expected constant input");
  return A;
}

// The existing C example's six step calls become one shared sequence before
// the dispatch. Both prefixes are pure adds. Finish calls remain on their
// respective edges. Run exactly these edits in both measurement modes.
void rewrite(Module &M, sandboxir::Context &Ctx) {
  Function *F = M.getFunction("branch_arms");
  Function *Step = M.getFunction("step");
  require(F && !F->isDeclaration() && F->arg_size() == 1 && Step,
          "expected the compiled branch-arms.c fixture");
  BasicBlock &Entry = F->getEntryBlock();
  auto *Branch = dyn_cast<CondBrInst>(Entry.getTerminator());
  require(Branch && Branch->getSuccessor(0)->getName() == "if.else" &&
              Branch->getSuccessor(1)->getName() == "if.then" &&
              Branch->getSuccessor(0)->getSinglePredecessor() == &Entry &&
              Branch->getSuccessor(1)->getSinglePredecessor() == &Entry,
          "unexpected branch_arms dispatch");
  Arm True = readArm(*Branch->getSuccessor(0), *F, *Step, "finish_even");
  Arm False = readArm(*Branch->getSuccessor(1), *F, *Step, "finish_odd");
  for (unsigned I = 0; I < True.Calls.size(); ++I)
    require(True.Calls[I]->getAttributes() == False.Calls[I]->getAttributes() &&
                True.Calls[I]->getCallingConv() ==
                    False.Calls[I]->getCallingConv() &&
                True.Calls[I]->getTailCallKind() ==
                    False.Calls[I]->getTailCallKind(),
            "incompatible step calls");

  Ctx.createFunction(F);
  if (Strategy == Sandbox)
    Ctx.save();
  auto *Insert = cast<sandboxir::CondBrInst>(Ctx.getValue(Branch));
  cast<sandboxir::Instruction>(Ctx.getValue(True.Add))->moveBefore(Insert);
  cast<sandboxir::Instruction>(Ctx.getValue(False.Add))->moveBefore(Insert);
  for (unsigned I = 0; I < True.Calls.size(); ++I) {
    auto *A = cast<sandboxir::CallInst>(Ctx.getValue(True.Calls[I]));
    auto *B = cast<sandboxir::CallInst>(Ctx.getValue(False.Calls[I]));
    auto *Arg = A->getArgOperand(0);
    if (Arg != B->getArgOperand(0)) {
      Arg = sandboxir::SelectInst::create(Insert->getCondition(), Arg,
                                          B->getArgOperand(0),
                                          Insert->getIterator(), Ctx);
      A->setArgOperand(0, Arg);
    }
    A->moveBefore(Insert);
    B->eraseFromParent();
  }
}

int64_t objectSize(const Module &M, TargetMachine &Target) {
  auto Copy = CloneModule(M);
  Copy->setDataLayout(Target.createDataLayout());
  SmallVector<char, 0> Bytes;
  raw_svector_ostream Buffer(Bytes);
  legacy::PassManager PM;
  require(!Target.addPassesToEmitFile(PM, Buffer, nullptr,
                                      CodeGenFileType::ObjectFile),
          "could not emit an object");
  PM.run(*Copy);
  auto Object = cantFail(object::ObjectFile::createObjectFile(
      MemoryBufferRef(Buffer.str(), "sandbox-merge.o")));
  int64_t Text = 0;
  for (const object::SectionRef &Section : Object->sections())
    if (Section.isText())
      Text += Section.getSize();
  return Text;
}

void writeIR(const Module &M, StringRef Path) {
  if (Path.empty())
    return;
  std::error_code EC;
  ToolOutputFile File(Path, EC, sys::fs::OF_Text);
  require(!EC, "could not open IR output");
  M.print(File.os(), nullptr);
  File.keep();
}

using Clock = std::chrono::steady_clock;
double elapsed(Clock::time_point Start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - Start)
      .count();
}
} // namespace

int main(int argc, char **argv) {
  cl::ParseCommandLineOptions(argc, argv);
  require(Trials > 0 && (Trials == 1 || Choice == Reject),
          "repeated trials require rejection");
  require(Choice != Measure || Codegen,
          "size selection requires code generation");
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto M = parseIRFile(Input, Diagnostic, Context);
  if (!M) {
    Diagnostic.print(argv[0], errs());
    return 1;
  }
  require(!verifyModule(*M, &errs()), "invalid original IR");
  std::unique_ptr<TargetMachine> Target;
  if (Codegen) {
    require(!InitializeNativeTarget() && !InitializeNativeTargetAsmPrinter(),
            "could not initialize native target");
    require(M->getTargetTriple().isAArch64(), "expected AArch64 input");
    std::string Error;
    const auto &Triple = M->getTargetTriple();
    auto *Backend = TargetRegistry::lookupTarget(Triple, Error);
    require(Backend != nullptr, Error);
    Target.reset(Backend->createTargetMachine(Triple, "", "", TargetOptions(),
                                              std::nullopt, M->getCodeModel()));
    require(Target && Target->isCompatibleDataLayout(M->getDataLayout()),
            "incompatible input and target layout");
  }

  int64_t Before = 0, After = 0;
  bool Keep = false;
  double CloneMS = 0, RewriteMS = 0, VerifyMS = 0, FinishMS = 0, CodegenMS = 0;
  auto Start = Clock::now();
  for (unsigned I = 0; I < Trials; ++I) {
    auto Begin = Clock::now();
    auto Candidate = Strategy == Clone ? CloneModule(*M) : nullptr;
    CloneMS += elapsed(Begin);
    Module &Rewritten = Candidate ? *Candidate : *M;
    if (Target) {
      Begin = Clock::now();
      Before = objectSize(*M, *Target);
      CodegenMS += elapsed(Begin);
    }
    {
      Begin = Clock::now();
      sandboxir::Context Ctx(Context);
      rewrite(Rewritten, Ctx);
      RewriteMS += elapsed(Begin);

      Begin = Clock::now();
      require(!verifyModule(Rewritten, &errs()), "invalid candidate IR");
      VerifyMS += elapsed(Begin);
      writeIR(Rewritten, CandidateOutput);
      if (Target) {
        Begin = Clock::now();
        After = objectSize(Rewritten, *Target);
        CodegenMS += elapsed(Begin);
      }
      Keep = Choice == Accept || (Choice == Measure && After < Before);
      Begin = Clock::now();
      if (Strategy == Sandbox) {
        if (Keep)
          Ctx.accept();
        else
          Ctx.revert();
      }
    }
    if (Keep && Candidate)
      M = std::move(Candidate);
    Candidate.reset();
    FinishMS += elapsed(Begin);
  }
  double TrialMS = elapsed(Start) / Trials;
  struct rusage Usage{};
  require(getrusage(RUSAGE_SELF, &Usage) == 0, "could not read peak RSS");
  require(!verifyModule(*M, &errs()), "invalid result IR");
  writeIR(*M, Output);
  outs() << json::Value(json::Object{{"trial_ms", TrialMS},
                                     {"clone_ms", CloneMS / Trials},
                                     {"rewrite_ms", RewriteMS / Trials},
                                     {"verify_ms", VerifyMS / Trials},
                                     {"finish_ms", FinishMS / Trials},
                                     {"codegen_ms", CodegenMS / Trials},
                                     {"peak_rss_kib", Usage.ru_maxrss},
                                     {"kept", Keep},
                                     {"before_text_bytes", Before},
                                     {"candidate_text_bytes", After}})
         << '\n';
}
