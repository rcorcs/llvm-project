# MergeReg

MergeReg is an LLVM 23 research prototype for merging two explicitly selected control-flow regions in one module. A region can be a basic block, a connected set of blocks with any number of entries and exits, or an entire function. The two regions can be in the same function, in different functions, or a mix of a partial region and a whole function.

## Build and run

```sh
cmake -S . -B build -DLLVM_DIR="$(llvm-config --cmakedir)"
cmake --build build
ctest --test-dir build --output-on-failure
```

Use `llvm-config` from LLVM 23.1.6 or a newer LLVM 23 release. On systems with versioned tools, use `llvm-config-23 --cmakedir` in the CMake command. The tests use `opt`, `lli`, and `FileCheck` from the same installation.

```sh
# Two arms of a conditional
build/mergereg input.ll --left=process:then --right=process:else -o output.ll

# Regions with different control flow, across functions
build/mergereg input.ll --left=encode:loop,body --right=decode:check,write -o output.ll

# Whole functions
build/mergereg input.ll --left=encode --right=decode -o output.ll
```

Use LLVM's printed numeric labels for unnamed blocks, for example `encode:3,7`. Entries are inferred from the incoming edges. Input can be LLVM assembly or bitcode. Output is LLVM assembly, written to standard output by default.

By default the tool screens short matches and accepts a verified rewrite only when LLVM's generic IR code-size estimate decreases. It writes the original module when the estimate rejects a merge or there is no profitable match. Use `--force` to exercise the transformation with smaller matches or to inspect a rewrite whose estimated size increases. The diagnostic on standard error reports the decision and, when code was generated, the two size estimates.

Use `--size-target=arm64-apple-macosx` or another target triple to compare the text-section bytes of generated objects at the final profitability step. The target must support object emission and match any data layout supplied by the input module. Measurement leaves the output IR's triple and layout as supplied.

See [worked C and LLVM IR examples](examples/README.md) for a runnable comparison with measured results.

Use `--alignment=lcs` for the default bounded longest common subsequence, `--alignment=run-aware` to charge for opening each shared run during global alignment, or `--alignment=positional` to compare instructions at the same offset. Block pairing uses the same greedy policy with all three modes. Both dynamic programs use positional matching when the matrix would exceed 65,536 cells.

`--merge-stats` writes JSON records to standard error, prefixed with `mergereg-stats:`. Each block-pair record counts shared instructions, shared instructions needing no operand choice, operand choices, emitted operand PHIs and selects, split dispatches, and join branches. The cleanup record compares IR totals in the affected functions before rewriting and in the candidate after cleanup, including any retained helper. These candidate statistics are available when the final size gate rejects the rewrite. See the [SPEC CPU 2026 alignment comparison](SPEC2026-ALIGNMENT-STUDY.md).

`--share-loop-latch` enables an experimental lowering for paired single-block loops with one external entry edge and compatible integer steps, exit comparisons, and backedge polarity. The rewrite combines the induction variables and compatible loop-carried values, emits a single latch, and keeps variant-specific payload and exits conditional. The paired loops and their corresponding available preheaders and entry guards keep short matching runs and go through the final size gate. The flag also reports the shared latches and loop-carried PHIs when used with `--merge-stats`. See the [FLAC loop-latch experiment](SPEC2026-LOOP-LATCH-STUDY.md).

The `size-estimates` record reports generic LLVM TTI code-size units for the original module and the verified candidate. With `--size-target` it also reports the target backend's TTI estimates for the same comparison. The target gate uses emitted object text bytes. See the [TTI profitability study](TTI-COST-STUDY.md).

## Rank candidate pairs

```sh
build/mergereg input.bc --rank-candidates=shingle --share-loop-latch -o candidates.jsonl
build/mergereg input.bc --rank-candidates=minhash --share-loop-latch -o candidates-lsh.jsonl
```

Ranking reads the IR and emits JSON Lines with a summary and ranked `--left` and `--right` selectors. It uses the selected aligner without rewriting or emitting an object. The shingle index searches typed instruction bigrams directly. MinHash/LSH searches buckets built from compact sketches of the same bigrams. Both share the candidate boundaries and search limits. Pass `--rank-watch=pairs.json` to trace a JSON array of objects with string `id`, `left`, and `right` fields without influencing selection. See the [SPEC ranker comparison](REGION-RANK-STUDY.md) for the budgets, trace stages, and replay results.

Use `--rank-family-cap=N` to defer extra boundary variants from the same seed family at the neighbor and alignment shortlists. A cap of zero is the default. Choose `--rank-family-scope=all`, `windows`, or `same-size` to control which variants share the cap. See the [matched-budget family cap study](REGION-RANK-FAMILY-STUDY.md).

Use `--rank-cost-aware` to try prioritizing coverage, live-outs, and compatible loop latches with a smaller alignment and output budget. The [smaller-budget comparison](REGION-RANK-STUDY.md#smaller-candidate-budget) lists the tested settings.

## Full LTO

On Linux, CMake builds `MergeRegLTO.so` when shared libLLVM is available. Load it into LLVM 23 lld for a `-flto=full` link. The standalone plugin searches whole functions, conditional branches, and general regions in order. It screens candidates on their affected functions and can commit multiple merges against a cumulative complete-module object-text baseline. The [Full LTO benchmark setup](experiments/lto/README.md) includes per-candidate attempt tracking, link flags, and the SPEC CPU 2026 runner.

## How it works

1. Represent both inputs as region bodies. For a multi-entry selection, lower cross-block SSA values before adding a dispatcher that records the actual incoming edge's destination. LLVM's `CodeExtractor` handles partial-region inputs, outputs, and exit dispatch. Whole functions enter the merge engine directly.
2. Pair basic blocks using an opcode-count filter and greedy alignment scoring. Use bounded longest-common-subsequence alignment for smaller blocks and positional alignment for large ones. The two regions can have different CFGs.
3. Emit each matched instruction run once. Incoming edges supply its operands, and a variant tag selects the correct unmatched runs and continuations. Edge-local parallel transfers preserve source PHIs, including loop-carried values. LLVM promotes the temporary value slots back to SSA.
4. For supported same-function CFGs, funnel the two call sites through one shared body and inline it once into the original function. Cross-function rewrites, and same-function cases whose surrounding CFG cannot be rewritten in place, call an internal helper. Whole-function merges preserve the original function entry points through wrappers and can accommodate differing parameter and result types.
5. Run the transformation on a cloned module, verify it, and accept it using the size estimate. Verification or legality errors produce a diagnostic and a nonzero exit code.

HyFM supplies the block-granular alignment and staged profitability ideas. HyBF's SEME-Fusion shows how to apply function-merging machinery at region scope. MergeReg extends that combination with general CFG entry routing and a common emitter for in-place and outlined placement. The published references are [HyFM](https://doi.org/10.1145/3461648.3463852) and [HyBF](https://doi.org/10.1145/3578360.3580267).

## Current scope

- The CLI can rank candidates or rewrite one explicitly selected pair per invocation. The Full LTO plugin selects candidates automatically on the combined module.
- Block selections must be disjoint, connected and reachable. The tool checks a conservative subset of LLVM IR. Exception handling, address-taken blocks, unusual calling conventions or ABI attributes, most intrinsics, and stack allocations inside a partial selection are among the cases it rejects.
- Transformed functions lose their debug information. The emitter drops metadata on the instructions it reconstructs.
- Object measurement covers text sections before linking. Linked binary size and runtime performance require separate measurements.

The regression suite checks the emitted IR shape, runs the LLVM verifier, and compares return results and side effects under `lli` across several inputs. It covers same-function branch arms and sequential blocks, cross-function loops with multiple exits, multi-entry selection with repeated switch destinations, whole-function merging, mixed granularity, and profitability and legality rejection.
