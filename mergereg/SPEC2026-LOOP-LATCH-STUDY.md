# Sharing loop latches and loop carried SSA in SPEC CPU 2026

The body-only FLAC order-3/order-4 merge (F1) passed the AArch64 size gate with all three aligners. The original object contained 4,796 text bytes. The earlier LCS candidate grew to 4,808 bytes, and the shared-latch candidate shrank to **4,784 bytes**. Relative to the earlier candidate, it reduced PHIs from **12 to 5** and conditional branches from **11 to 8** in the affected function. The accepted function has one induction PHI for the merged loop, one conditional dispatch for the order-specific arithmetic, and one backedge test.

A [short-run follow-up](#retaining-short-runs) kept the two guarded cases, F5 and F6, under the normal size gate.

## What changed

The opt-in `--share-loop-latch` starts with the basic-block pairs already selected by the existing aligner. An eligible pair consists of two conditional self-loops with one external incoming edge each, compatible constant integer increments and invariant-bound comparisons, and the same backedge polarity. The emitter pairs the induction variables first, combines the remaining type-compatible carried values, and preserves any unmatched recurrence in its own PHI. It emits a common increment, comparison, and backedge. The variant chooses private instruction sequences and, when needed, the exit continuation.

F1 shares its sample loads, output address, residual store, and loop control. The two private paths compute different residuals. An incoming PHI selects the residual to store when those paths rejoin. The order-4-only history load stays in the order-4 path. F7 also shares the restoration recurrence in addition to the induction variable. Multi-block loops and incompatible self-loops continue through the ordinary emitter. The experiment keeps the flag opt-in and uses the same explicit region selections.

## Rerun

The [previous 23 cases](SPEC2026-MANUAL-STUDY.md) were run with positional, LCS, and run-aware alignment, both with and without `--force`, and with the latch optimization disabled and enabled. That produced **276 runs and 154 measured candidate objects**. The baseline reproduced the previous alignment study's outcomes on every run. No size outcome changed when the flag was enabled and no latch was shared. The [raw JSONL data](SPEC2026-LOOP-LATCH-STATS.jsonl) includes per-pair latch and recurrence counts.

The tables use LCS, the default. Counts cover the affected functions plus any retained helper after cleanup. **Branches** counts LLVM `br` instructions, with conditional branches also shown separately. Text size covers the AArch64 ELF translation unit. The arrows compare the old candidate with the shared-latch candidate. The original object size is provided to distinguish an improvement over the old candidate from a profitable merge.

### Normal profitability gate

| Case | PHIs | Branches | Conditional branches | Original text | Candidate text |
| --- | ---: | ---: | ---: | ---: | ---: |
| F1 Predictor orders 3 and 4, bodies | 12 → 5 | 22 → 18 | 11 → 8 | 4,796 B | 4,808 → **4,784 B** |
| F2 Order-3 prediction and restoration | 25 → 20 | 30 → 32 | 18 → 17 | 4,796 B | 4,904 → 4,880 B |
| F3 Sequential LPC loops | 15 → 10 | 13 → 15 | 8 → 8 | 11,344 B | 11,536 → 11,508 B |
| F4 Full and partial LPC loops | 10 → 8 | 16 → 14 | 10 → 8 | 11,344 B | 11,508 → 11,480 B |
| F5 Predictor orders 3 and 4, with guards | 19 → 8 | 25 → 21 | 11 → 9 | 4,796 B | 4,824 → 4,808 B |
| F6 Predictor orders 1 and 2, with guards | 19 → 8 | 25 → 21 | 11 → 9 | 4,796 B | 4,848 → 4,820 B |
| F7 Restoration orders 3 and 4, with guards | 24 → 11 | 22 → 21 | 10 → 9 | 4,796 B | 4,844 → 4,824 B |
| F8 Full and partial LPC loops, with preheaders | 19 → 9 | 18 → 17 | 10 → 9 | 11,344 B | 11,508 → 11,496 B |
| W1 Whole predictor and restoration functions | 51 → 37 | 33 → 37 | 19 → 19 | 4,796 B | 4,908 → 4,940 B |

F1 was the only new acceptance under the normal gate. In F1, the emitted candidate kept the same number of shared instructions under LCS, at ten. Operand choices fell from four to one, and split dispatches fell from two to one. The accepted function itself shrank from 296 to 284 bytes compared with the original. Its static AArch64 disassembly still contains 14 conditional branch instructions, so the lower IR count relative to the old candidate should not be interpreted as a reduction in machine conditional branches relative to the original.

### Forced inspection

| Case | PHIs | Branches | Conditional branches | Candidate text |
| --- | ---: | ---: | ---: | ---: |
| F1 | 15 → 6 | 21 → 17 | 11 → 8 | 4,816 → **4,788 B** |
| F2 | 33 → 16 | 36 → 29 | 20 → 16 | 4,956 → 4,920 B |
| F3 | 21 → 11 | 15 → 14 | 9 → 8 | 11,564 → 11,524 B |
| F4 | 10 → 8 | 16 → 14 | 10 → 8 | 11,508 → 11,480 B |
| F5 | 15 → 6 | 23 → 19 | 12 → 9 | 4,808 → **4,780 B** |
| F6 | 12 → 5 | 24 → 20 | 12 → 9 | 4,828 → **4,792 B** |
| F7 | 34 → 14 | 24 → 20 | 12 → 9 | 4,860 → 4,820 B |
| F8 | 22 → 8 | 19 → 15 | 11 → 9 | 11,532 → 11,496 B |
| W1 | 91 → 31 | 63 → 41 | 37 → 27 | 5,008 → 4,884 B |

The forced F5 and F6 candidates also beat the original, by 16 and 4 bytes under LCS. Forced positional alignment reached 4,776 bytes on F5, saving 20 bytes. Forced mode changes which short runs are retained before code generation. These results motivate re-evaluating individual run costs once a loop shares its latch. The normal W1 regression also shows why the final size check still matters when several loop pairs interact inside a whole-function merge.

## Verification and reproduction

LLVM verified every emitted output. The native AArch64/Linux FLAC harness matched the original output in 30 checks. It covered the eight FLAC region cases and W1 under all three forced alignment modes, plus the three accepted non-forced F1 variants. Regular and sanitizer regression suites passed, including a shared-latch test that carries unmatched state and a switch-arm merge that preserves the exit value. These were focused tests of the affected functions.

```sh
build/mergereg fixed.bc \
  --left=FLAC__fixed_compute_residual:for.body32 \
  --right=FLAC__fixed_compute_residual:for.body58 \
  --alignment=lcs --merge-stats --share-loop-latch \
  --size-target=aarch64-unknown-linux-gnu -o fixed-merged.ll
```

Omit `--share-loop-latch` for the baseline and add `--force` for forced inspection. The [manual study](SPEC2026-MANUAL-STUDY.md) lists the other selectors and bitcode build settings.

## Retaining short runs

Keeping short runs in the paired loop bodies alone left both guarded cases larger than the original. The earlier forced candidates also shared one instruction in each guard and preheader. Extending retention to those directly connected setup blocks reproduced the forced savings with the ordinary size gate enabled.

| Case | Original | Positional candidate | LCS candidate | Run-aware candidate |
| --- | ---: | ---: | ---: | ---: |
| F5 Predictor orders 3 and 4, with guards | 4,796 B | 4,776 B (−20 B) | 4,780 B (−16 B) | 4,780 B (−16 B) |
| F6 Predictor orders 1 and 2, with guards | 4,796 B | 4,792 B (−4 B) | 4,792 B (−4 B) | 4,792 B (−4 B) |

All six candidates passed the size gate. F1 continued to save 12 bytes with positional alignment. Its LCS and run-aware savings fell from 12 to 8 bytes after retaining the extra short runs. The same explicit region selectors were used throughout.
