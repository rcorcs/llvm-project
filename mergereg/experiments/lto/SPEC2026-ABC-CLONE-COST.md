# Whole-module cloning cost on ABC

MergeReg now releases a failed trial clone before allocating its replacement. It also emits the first candidate and releases its clone before allocating the stock baseline clone. Each full-object size decision still uses native AArch64 code generation. The LTO log now includes full-module clone count, clone time, and native object emission time.

The replay used optimized ABC Full LTO bitcode and 16 whole-function selectors from the archived standalone run. The replay fixed CFG-sharing lowering for every pair, verified the rewritten module, and compared structural IR hashes. It starts with the stock module and discards the candidate after each trial. The original module verified and retained its structural hash in every run. All six native trials emitted 5,964,288 text bytes, above the 5,893,348-byte full stock object baseline measured in the [ABC gap audit](SPEC2026-ABC-GAP.md). This experiment measures the cost of a trial, including one that would fail profitability.

## Timings

Each measurement used a fresh process on AArch64 Linux with LLVM 23.1.6. The modes alternated. The IR-only comparison has five repetitions per mode, and the native comparison has three. Wall time includes isolation, rewriting, verification, the candidate hash, and disposal. It excludes input parsing and the checks on the preserved original.

| Work | Whole-module clone, wall | Copy-on-write, wall | Time in explicit clone | Native emission with explicit clone |
| --- | ---: | ---: | ---: | ---: |
| Rewrite and verify | 7.30 s | 4.79 s | 2.11 s | |
| Rewrite, verify and emit AArch64 object | 39.25 s | 37.19 s | 2.18 s | 31.63 s |

Copy-on-write uses a forked child in a standalone, explicitly single-threaded benchmark. The child modifies its inherited IR and reports measurements back through a pipe. The production pass retains explicit cloning in the LLD process. These timings characterize one ABC trial and leave the full search-and-link speedup unmeasured.

## Peak memory on retries

The retry comparison simulates three discarded trials of the same rewrite without native code generation. Each condition runs in three fresh processes. The only changed lifetime is whether the prior candidate remains alive until allocation of its replacement finishes.

| Retry policy | Median peak RSS | Median wall time |
| --- | ---: | ---: |
| Retain old clone through replacement allocation | 1,489 MiB | 22.86 s |
| Release old clone before replacement allocation | 1,206 MiB | 22.29 s |

Early release cut median peak RSS by **19.0%** in this retry workload. The production changes preserve the native size gate and search. Both LLVM 23 test suites passed.

## Reproduce

Build the [replay probe](abc-clone-cost.cpp) against LLVM 23. Supply the optimized stock LTO bitcode from the gap audit and a JSON array of paired selectors. The probe defaults to CFG-sharing lowering for pairs without a `fuse` field. For this study, the batch is the first 16 entries of `lto[0].accepted` in the [per-candidate ABC record](spec2026-abc-per-candidate-results.jsonl).

```sh
llvm=/usr/lib/llvm-23/bin
"$llvm/clang++" $("$llvm/llvm-config" --cxxflags) -std=c++20 -O2 \
  experiments/lto/abc-clone-cost.cpp -o /tmp/abc-clone-cost \
  $("$llvm/llvm-config" --ldflags --libs --system-libs)
/tmp/abc-clone-cost stock.0.4.opt.bc batch.json clone native
/tmp/abc-clone-cost stock.0.4.opt.bc batch.json fork native
/tmp/abc-clone-cost stock.0.4.opt.bc batch.json retry-retain ir
/tmp/abc-clone-cost stock.0.4.opt.bc batch.json retry-release ir
```

[Raw timings and validation hashes](spec2026-abc-clone-cost-results.jsonl)
