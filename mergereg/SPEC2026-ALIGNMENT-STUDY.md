# Instruction alignment and merge overhead on SPEC CPU 2026

The [loop-latch follow-up](SPEC2026-LOOP-LATCH-STUDY.md) repeats these cases with shared loop-carried SSA and a common backedge.

## Alignment methods

MergeReg greedily pairs basic blocks by trying blocks with overlapping opcode counts and claiming the best available partner. Within each block pair, the default uses bounded longest-common-subsequence dynamic programming to maximize the number of compatible instruction matches. It falls back to positional matching when the matrix would exceed 65,536 cells.

HyFM's Needleman–Wunsch configuration uses a match score of +2, a gap score of −1, and disallows mismatch diagonals. With fixed sequence lengths, every additional match replaces two gaps and increases the score by four. That objective already maximizes the number of matches, as LCS does. The experimental global aligner adds a charge of three per contiguous shared run, representing two incoming branches and one split dispatch. It maximizes `4 × matches − 3 × runs` under the same compatibility rules. A separate positional mode provides a control. The experiment keeps LCS as the default. [HyFM Needleman–Wunsch implementation](https://github.com/rcorcs/llvm-project/blob/hyfm11/llvm/include/llvm/ADT/SANeedlemanWunsch.h)

## Measurement

I reran the [23 manually chosen pairs](SPEC2026-MANUAL-STUDY.md) with all three alignment modes, both normally and with `--force`, for 138 runs. The LLVM input, requested region boundaries, block-pairing policy, cleanup, and AArch64 ELF text measurement stayed the same across modes. The emitter repair described below applies to all three modes in this rerun. The [JSONL data](SPEC2026-ALIGNMENT-STATS.jsonl) contains the per-block counts and status for every trial.

- **Shared** counts compatible instruction pairs emitted once. **Perfect** means every corresponding operand already has the same remapped value at emission. A later cleanup can eliminate some of the operand differences.
- **Operand choices** counts differing operand positions. Each can require an incoming PHI, an in-block `select`, or both. The per-block records count these emitted instructions separately.
- **Splits** counts static variant dispatches emitted for each block pair. Every shared run also emits two incoming join branches. Cleanup can remove or combine these edges.
- **Post-cleanup deltas** compare the original affected functions with the same functions plus any retained helper in the candidate. They include changes from boundary handling and cleanup. These totals describe IR instructions, and PHIs can have a machine-code cost through edge copies and register pressure even when they emit no direct instruction.

## Results

No region pair passed the normal text-size gate in any mode. The Zstandard whole-function control W3 was accepted by all three. Its text savings were 4 bytes with positional matching and 68 bytes with either dynamic program.

The next table uses the **11 region pairs that emitted a candidate in all three forced modes**. It excludes whole-function controls and SQLite S5, where positional matching found no compatible run. Totals sum separately measured rewrites of the same input modules and are useful for comparing the methods. They do not represent a combined application of the rewrites.

| Alignment | Block pairs | Shared | Perfect | Operand choices | Emitted operand PHIs / selects | Split dispatches | Sum of text deltas |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Positional | 17 | 69 | 45 | 29 | 29 / 0 | 28 | +1,180 B |
| LCS | 18 | 156 | 96 | 75 | 75 / 2 | 46 | +1,024 B |
| Run-aware | 18 | 156 | 96 | 74 | 74 / 2 | 45 | +1,020 B |

| Alignment | Blocks | Selects | PHIs | Conditional branches | Loads | Stores | Calls |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Positional | +97 | −2 | +87 | +37 | −2 | +4 | +37 |
| LCS | +111 | +16 | +123 | +45 | −13 | −15 | +37 |
| Run-aware | +111 | +14 | +120 | +45 | −13 | −15 | +37 |

The run-aware objective made a clear difference on the synthetic regression. Both dynamic programs shared all three available instructions. Charging for runs reduced the split count from two to one and the post-cleanup select count from two to one. On the SPEC sample, gains from this scoring change were small. For the six region pairs with a measured candidate under all normal gates, run-aware actually increased total text growth from 244 to 256 bytes versus LCS.

### Where the overhead shows up

- **FLAC F1, predictor loop switch cases.** Normal LCS shared ten instructions, six perfectly, with four operand choices and two splits. Cleanup added eight PHIs and three conditional branches across the affected function, with zero net selects. The object still grew 12 bytes. This is the best case for sharing the loop latch and carrying one induction variable.
- **FLAC F7, guarded restoration loops.** Forced run-aware and LCS both shared 16 instructions. Run-aware reduced operand choices from 11 to 10, splits from seven to six, and post-cleanup selects from five to three above baseline. Growth fell from 64 to 60 bytes. With the normal gate, run-aware retained two profitable runs while LCS retained one, and growth increased from 48 to 60 bytes. The early short-run filter acts after alignment, so minimizing raw run count can still change which runs survive.
- **Zstandard Z1, cross-function reset blocks.** With the normal gate, LCS shared 23 instructions, 20 perfectly, with three operand choices and three splits. The candidate grew 64 bytes even though it had one fewer select after cleanup. The affected functions and helper gained five conditional branches and ten calls, including intrinsic calls introduced by boundary handling. Positional matching used one split and zero operand choices, but shared only eight instructions and grew text by 132 bytes.
- **SQLite S4, binding setup.** All three forced modes shared the three setup instructions perfectly, with no operand choices and one split. The text still grew by 104 bytes. This is a short match where the surrounding rewrite costs dominate.
- **FLAC F5, guarded predictor loops.** Positional matching came closest in the forced trials at **+4 bytes**, sharing eight instructions with one operand choice and three splits across the selected blocks. Forced LCS shared 15 with eight choices and six splits for **+12 bytes**. The larger match brought more overhead in this case.

The measurements favor trying several alignments and scoring them after the first cleanup. The most useful next improvements are to share loop latches and PHIs, account for boundary costs in the first profitability tier, and distinguish entry-only dispatch from a dispatch repeated each iteration. Retain LCS as the default until a stronger objective improves real code size on more examples.

## Correctness check

The manual study found a dominance failure when one variant used a result from earlier in the shared run and the other used an incoming value. The emitter now transports predecessor-local values through an incoming PHI and makes the choice inside the shared run, where its local definitions dominate. If both values are already available inside the shared run, it can select between them directly. The previously failing F2 region pair and W1 whole-function control now emit verifier-valid candidates.

The eight FLAC region pairs and W1 matched the original native AArch64 output when forced under each alignment mode, for 27 differential checks. The regular and sanitizer regression suites also passed. The focused native harnesses exercised the fixed predictor and LPC routines, without running the full SPEC workloads.

## Reproduce a comparison

```sh
build/mergereg fixed.bc \
  --left=FLAC__fixed_compute_residual:for.body32 \
  --right=FLAC__fixed_compute_residual:for.body58 \
  --alignment=run-aware --merge-stats --force \
  --size-target=aarch64-unknown-linux-gnu -o fixed-merged.ll
```

Repeat with `--alignment=lcs` and `--alignment=positional`. Drop `--force` to exercise ordinary profitability. JSON records on standard error begin with `mergereg-stats:`.
