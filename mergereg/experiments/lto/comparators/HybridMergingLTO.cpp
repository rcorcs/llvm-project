#include "llvm/IR/Verifier.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Plugins/PassPlugin.h"
#include "llvm/Support/JSON.h"
#include "llvm/Transforms/IPO/FunctionMerging.h"
#include "llvm/Transforms/Scalar/HybridBranchFusion.h"

#include <chrono>
#include <cstdlib>

using namespace llvm;

namespace {
class HybridMergingLTO : public PassInfoMixin<HybridMergingLTO> {
  const bool RunHyFM;
  const bool RunHyBF;

public:
  HybridMergingLTO(bool RunHyFM, bool RunHyBF)
      : RunHyFM(RunHyFM), RunHyBF(RunHyBF) {}

  PreservedAnalyses run(Module &M, ModuleAnalysisManager &MAM) {
    PreservedAnalyses Result = PreservedAnalyses::all();
    auto Run = [&](StringRef Name, auto Pass) {
      const auto Start = std::chrono::steady_clock::now();
      auto Preserved = Pass.run(M, MAM);
      if (verifyModule(M, &errs()))
        report_fatal_error(Twine(Name) + " generated invalid LLVM IR");
      MAM.invalidate(M, Preserved);
      Result.intersect(std::move(Preserved));
      const double Milliseconds = std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - Start).count();
      errs() << "hybrid-lto: "
             << json::Value(json::Object{{"pass", Name},
                                         {"milliseconds", Milliseconds}})
             << '\n';
    };
    // Both papers use HyFM's pairwise block aligner for the measured modes.
    EnableHyFMPA = true;
    if (RunHyFM)
      Run("hyfm", FunctionMergingPass());
    if (RunHyBF)
      Run("hybf", HybridBranchFusionModulePass());
    EnableHyFMPA = false;
    return Result;
  }
};
}

extern "C" LLVM_ATTRIBUTE_WEAK LLVM_EXTERNAL_VISIBILITY PassPluginLibraryInfo
llvmGetPassPluginInfo() {
  return {LLVM_PLUGIN_API_VERSION, "HybridMergingLTO", LLVM_VERSION_STRING,
          [](PassBuilder &PB) {
            PB.registerFullLinkTimeOptimizationLastEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel) {
                  const char *Setting = std::getenv("HYBRID_LTO_MODE");
                  StringRef Mode = Setting ? Setting : "hyfm-hybf";
                  if (Mode != "hyfm" && Mode != "hybf" && Mode != "hyfm-hybf")
                    report_fatal_error("HYBRID_LTO_MODE must be hyfm, hybf or hyfm-hybf");
                  MPM.addPass(HybridMergingLTO(Mode != "hybf", Mode != "hyfm"));
                });
          }};
}
