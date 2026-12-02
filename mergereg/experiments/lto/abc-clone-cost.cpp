// Linux replay of the production merge, verifier and native size emitter.
// The forked mode requires a standalone single-threaded LLVM process.
#define MERGEREG_LTO_PLUGIN
#include "../../MergeReg.cpp"
#include "llvm/IR/StructuralHash.h"
#include <cerrno>
#include <dirent.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using Clock = std::chrono::steady_clock;

double elapsed(Clock::time_point Start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - Start)
      .count();
}

struct Measurement {
  double Clone = 0;
  double Rewrite = 0;
  double Verify = 0;
  double Codegen = 0;
  double Cleanup = 0;
  uint64_t Hash = 0;
  int64_t Text = -1;
  bool OK = false;
};

Measurement measure(Module &M, ArrayRef<LTOTrial> Batch, TargetMachine &Target,
                    bool Codegen) {
  Measurement Result;
  auto Start = Clock::now();
  for (const auto &Trial : Batch) {
    auto Changed =
        merge(M, Trial.Pair.first, Trial.Pair.second, false, Trial.FuseCFG);
    if (!Changed) {
      logAllUnhandledErrors(Changed.takeError(), errs(), "replay: ");
      return Result;
    }
    if (!*Changed)
      return Result;
  }
  removeLocalWrappers(M, Batch);
  Result.Rewrite = elapsed(Start);
  Start = Clock::now();
  if (verifyModule(M, &errs()))
    return Result;
  Result.Verify = elapsed(Start);
  Result.Hash = StructuralHash(M, true);
  if (Codegen) {
    Start = Clock::now();
    auto Size = emitObjectSize(M, Target);
    if (!Size) {
      logAllUnhandledErrors(Size.takeError(), errs(), "codegen: ");
      return Result;
    }
    Result.Text = *Size;
    Result.Codegen = elapsed(Start);
  }
  Result.OK = true;
  return Result;
}

bool singleThreaded() {
  DIR *Tasks = opendir("/proc/self/task");
  if (!Tasks)
    return false;
  unsigned Count = 0;
  while (dirent *Task = readdir(Tasks))
    Count += Task->d_name[0] != '.';
  closedir(Tasks);
  return Count == 1;
}

Measurement forkTrial(Module &M, ArrayRef<LTOTrial> Batch,
                      TargetMachine &Target, bool Codegen) {
  if (!singleThreaded())
    report_fatal_error("the standalone fork probe requires exactly one thread");
  int Pipe[2];
  if (pipe(Pipe) < 0)
    report_fatal_error("could not open the result pipe");
  pid_t PID = fork();
  if (PID < 0)
    report_fatal_error("could not fork the trial process");
  if (PID == 0) {
    close(Pipe[0]);
    Measurement Result = measure(M, Batch, Target, Codegen);
    ssize_t Written;
    do {
      Written = write(Pipe[1], &Result, sizeof(Result));
    } while (Written < 0 && errno == EINTR);
    _exit(Written == sizeof(Result) && Result.OK ? 0 : 1);
  }
  close(Pipe[1]);
  Measurement Result;
  auto *Bytes = reinterpret_cast<char *>(&Result);
  size_t Read = 0;
  while (Read < sizeof(Result)) {
    ssize_t Count = read(Pipe[0], Bytes + Read, sizeof(Result) - Read);
    if (Count < 0 && errno == EINTR)
      continue;
    if (Count <= 0)
      break;
    Read += Count;
  }
  close(Pipe[0]);
  int Status = 0;
  pid_t Waited;
  do {
    Waited = waitpid(PID, &Status, 0);
  } while (Waited < 0 && errno == EINTR);
  if (Waited != PID || !WIFEXITED(Status) || WEXITSTATUS(Status) != 0 ||
      Read != sizeof(Result))
    report_fatal_error("trial process did not return a successful measurement");
  return Result;
}
} // namespace

int main(int Argc, char **Argv) {
  InitLLVM Init(Argc, Argv);
  if (Argc != 5)
    report_fatal_error(
        "usage: abc-clone-cost STOCK.bc BATCH.json MODE ir|native");
  StringRef Mode = Argv[3], Work = Argv[4];
  const bool Retry = Mode == "retry-retain" || Mode == "retry-release";
  if ((Mode != "clone" && Mode != "fork" && !Retry) ||
      (Work != "ir" && Work != "native") || (Retry && Work != "ir"))
    report_fatal_error("expected clone|fork and ir|native, or "
                       "retry-retain|retry-release and ir");
  InitializeAllTargetInfos();
  InitializeAllTargets();
  InitializeAllTargetMCs();
  InitializeAllAsmParsers();
  InitializeAllAsmPrinters();
  LLVMContext Context;
  SMDiagnostic Diagnostic;
  auto M = parseIRFile(Argv[1], Diagnostic, Context);
  if (!M) {
    Diagnostic.print(Argv[0], errs());
    return 1;
  }
  ExitOnError Check;
  auto Buffer = Check(errorOrToExpected(MemoryBuffer::getFile(Argv[2])));
  auto Input = Check(json::parse(Buffer->getBuffer()));
  const auto *Pairs = Input.getAsArray();
  if (!Pairs || Pairs->empty())
    report_fatal_error("expected a nonempty batch");
  SmallVector<LTOTrial> Batch;
  for (const auto &Row : *Pairs) {
    auto *Pair = Row.getAsObject();
    if (!Pair || !Pair->getString("left") || !Pair->getString("right"))
      report_fatal_error(
          "expected left and right function or region selectors");
    Batch.push_back(
        {{Pair->getString("left")->str(), Pair->getString("right")->str()},
         Pair->getBoolean("fuse").value_or(true),
         {}});
  }

  auto Target = Check(ltoSizeTarget(*M));
  auto Before = StructuralHash(*M, true);
  auto Start = Clock::now();
  Measurement Result;
  const unsigned Attempts = Retry ? 3 : 1;
  if (Mode == "fork") {
    Result = forkTrial(*M, Batch, *Target, Work == "native");
  } else {
    std::unique_ptr<Module> Candidate;
    double Clone = 0, Cleanup = 0, Rewrite = 0, Verify = 0;
    for (unsigned I = 0; I < Attempts; ++I) {
      auto CloneStart = Clock::now();
      auto Next = CloneModule(*M);
      Clone += elapsed(CloneStart);
      auto CleanupStart = Clock::now();
      Candidate = std::move(Next);
      Cleanup += elapsed(CleanupStart);
      Result = measure(*Candidate, Batch, *Target, Work == "native");
      if (!Result.OK)
        report_fatal_error("failed to rewrite the trial batch");
      Rewrite += Result.Rewrite;
      Verify += Result.Verify;
      if (Mode == "retry-release") {
        CleanupStart = Clock::now();
        Candidate.reset();
        Cleanup += elapsed(CleanupStart);
      }
    }
    auto CleanupStart = Clock::now();
    Candidate.reset();
    Result.Clone = Clone;
    Result.Cleanup = Cleanup + elapsed(CleanupStart);
    Result.Rewrite = Rewrite;
    Result.Verify = Verify;
  }
  double Wall = elapsed(Start);
  struct rusage Usage{};
  if (getrusage(RUSAGE_SELF, &Usage) != 0)
    report_fatal_error("could not read process resource usage");
  if (!Result.OK || verifyModule(*M, &errs()) ||
      StructuralHash(*M, true) != Before)
    report_fatal_error("trial failed or original IR changed");

  outs() << json::Value(json::Object{{"mode", Mode.str()},
                                     {"work", Work.str()},
                                     {"pairs", Batch.size()},
                                     {"attempts", Attempts},
                                     {"parent_peak_rss_kib", Usage.ru_maxrss},
                                     {"clone_ms", Result.Clone},
                                     {"rewrite_ms", Result.Rewrite},
                                     {"verify_ms", Result.Verify},
                                     {"codegen_ms", Result.Codegen},
                                     {"cleanup_ms", Result.Cleanup},
                                     {"wall_ms", Wall},
                                     {"original_hash", utohexstr(Before)},
                                     {"candidate_hash", utohexstr(Result.Hash)},
                                     {"text_bytes", Result.Text}})
         << '\n';
}
