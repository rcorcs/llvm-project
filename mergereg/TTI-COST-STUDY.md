# MergeReg TTI profitability on AArch64

The AArch64 backend's TTI was useful as a conservative rejection signal. Its zero cutoff was a poor replacement for the object-size gate. Among 169 measured normal SPEC trials, generic TTI identified 37 of 46 profitable trials and would also have accepted 38 regressions. AArch64 TTI identified 28 of the 46 profitable trials and would have accepted 27 regressions. A threshold fitted separately in each leave-one-benchmark-out fold would have avoided 76 of 169 candidate measurements, preserving every observed win. The same threshold range needs an independent shadow run before it can justify skipping code generation.

## Method and coverage

LLVM 23.1.6 verified each candidate before estimating it or measuring its AArch64 Linux ELF text. Estimates are the sum of `TCK_CodeSize` costs before and after the normal candidate cleanup. The generic estimate uses the module's data layout. The target estimate uses the AArch64 `TargetMachine`'s per-function TTI and the same layout and triple as object emission. Both skip debug intrinsics and use one unit for an invalid instruction cost. A positive saving means that the candidate is smaller.

The study covers both sets of manual SPEC selections, all six worked examples, and all 15 selection pairs in the regression suite, including its two intentional invalid inputs. SPEC inputs are the original Clang 19.1.1 bitcode. The three C examples were rebuilt with Clang 23.1.6 at `-O1`. Each pair used LCS, run-aware, and positional alignment, with shared loop latches enabled. Normal mode and `--force` are separate experiments because forcing changes which matching runs the transformation can keep.

| Input | Pairs | Normal measured / attempted | Forced measured / attempted | Pairs measured in either mode |
|---|---:|---:|---:|---:|
| First SPEC study | 23 | 37 / 69 | 44 / 69 | 15 |
| Follow-up SPEC study | 60 | 132 / 180 | 148 / 180 | 50 |
| Worked C and LLVM examples | 6 | 17 / 18 | 18 / 18 | 6 |
| Regression fixtures | 15 | 20 / 45 | 38 / 45 | 13 |
| Total | 104 | 206 / 312 | 248 / 312 | 84 |

Of the 170 unmeasured runs, 120 stopped on an invalid or unsupported selection and 50 produced no matching candidate. Those runs have no final TTI score or byte measurement. The raw data records the reason for each one. The 18 unmeasured SPEC pairs comprise eight first-study pairs and ten follow-up pairs.

## How often the two estimates agree with code generation

Each model predicts a win when its estimated saving is strictly positive. The four counts in each cell are **correct accepts / incorrect accepts / missed wins / correct rejects**. A tie in object size is a reject.

| Population | Measured | Actual wins | Generic TTI | AArch64 TTI |
|---|---:|---:|---:|---:|
| First SPEC, normal | 37 | 11 | 11 / 3 / 0 / 23 | 2 / 0 / 9 / 26 |
| Follow-up SPEC, normal | 132 | 35 | 26 / 35 / 9 / 62 | 26 / 27 / 9 / 70 |
| All SPEC, normal | 169 | 46 | 37 / 38 / 9 / 85 | 28 / 27 / 18 / 96 |
| All SPEC, forced | 192 | 43 | 35 / 46 / 8 / 103 | 25 / 29 / 18 / 120 |
| Examples, normal | 17 | 6 | 6 / 3 / 0 / 8 | 6 / 3 / 0 / 8 |
| Examples, forced | 18 | 6 | 6 / 3 / 0 / 9 | 6 / 3 / 0 / 9 |
| Fixtures, normal | 20 | 3 | 3 / 3 / 0 / 14 | 3 / 3 / 0 / 14 |
| Fixtures, forced | 38 | 3 | 3 / 3 / 0 / 32 | 3 / 3 / 0 / 32 |

Across normal SPEC trials, the incorrect generic accepts represented 4,960 bytes of growth and the missed wins represented 420 bytes of savings. The corresponding AArch64 TTI totals were 4,332 and 632 bytes. These trial-level totals count alternate aligners and overlapping pairs separately. Multiplying one estimate unit by four as a rough AArch64 byte comparison gives a mean absolute error of 96.5 bytes for generic TTI and 79.6 for AArch64 TTI, with medians of 60 and 44 bytes.

The trade-off held across aligners. In normal SPEC trials, LCS and run-aware each found 16 actual wins. Generic TTI would have accepted 13 of each, and AArch64 TTI 10 of each. Positional found 14, of which the two estimates would have accepted 11 and 8. All 30 normal in-place SPEC candidates scored as wins under generic TTI, including 12 regressions. AArch64 TTI caught six of those regressions and missed seven of the 18 actual in-place wins.

## Cases that explain the errors

All rows below use normal LCS except the explicitly forced X8 row. Scores and bytes are savings, so negative means growth.

| Case | Generic units | AArch64 units | Measured text | Bytes saved |
|---|---:|---:|---:|---:|
| FLAC predictor F5 | +6 | 0 | 4,740 → 4,724 | +16 |
| FLAC predictor F6 | +3 | −1 | 4,740 → 4,736 | +4 |
| Zstandard decoder reset W3 | +6 | −2 | 12,524 → 12,456 | +68 |
| LBM collision L2 | +55 | +38 | 7,096 → 7,400 | −304 |
| LBM velocity-field L3 | +43 | +27 | 7,096 → 6,984 | +112 |
| FLAC bitwriter B5 | +24 | +15 | 8,940 → 9,248 | −308 |
| NAB writer N2 | −7 | −7 | 14,944 → 14,884 | +60 |
| CPython constructors P5 | −6 | −5 | 41,336 → 41,316 | +20 |
| ASTC weight error T8 | +17 | +10 | 11,884 → 11,796 | +88 |
| XZ decoder X8, forced | −30 | −13 | 12,992 → 12,948 | +44 |
| C sequential example | +12 | +12 | 204 → 284 | −80 |

I re-emitted five exact normal LCS candidates, including the rejected ones, with `llc -O2` and confirmed the recorded text sizes. In L2, one parent grew 16 bytes and the other shrank 8, while the new helper added 296. In B5, the helper added 280 and the two parents grew 12 and 16. N2 moved 208 bytes of original function bodies into a 128-byte helper and two wrappers totaling 20 bytes. In F5, the predictor itself shrank 296 → 280. In the sequential example, the original function grew 140 → 220 despite removing six IR call sites, with seven extra PHIs after cleanup. A flat surcharge on helpers, calls, or PHIs risks mixing cases with different ABI and live-value costs.

## Tuning strategy

Use AArch64 TTI to flag likely losers in shadow mode. Keep emitted text as the acceptance criterion. The table counts how many of the 169 verified normal SPEC candidates would have skipped candidate code generation. To test generalization within the corpus, I held out each of the ten benchmarks with measured candidates and selected the threshold on the other nine. The threshold maximized training skips subject to zero missed training wins. Each rule was evaluated independently. Added call and branch counts come from the post-cleanup IR, with only positive increases charged.

| Score for the rejection screen | Held-out candidates skipped | Missed wins | Bytes of missed savings |
|---|---:|---:|---:|
| Generic TTI saving | 72 | 6 | 360 |
| AArch64 TTI saving | 76 | 0 | 0 |
| AArch64 saving minus 1 per added conditional branch | 85 | 6 | 360 |
| AArch64 saving minus 2 per added call-like instruction | 48 | 1 | 16 |
| AArch64 saving with both penalties | 52 | 1 | 16 |

The simple AArch64 rule selected a minimum estimated loss of eight units in nine folds and nine units in one. A fixed eight-unit threshold retrospectively flags 79 of 169 normal SPEC candidates and misses none of the 46 wins. It also flags 13 of 37 normal worked-example and regression candidates with no missed wins. It would miss the forced X8 win under both LCS and run-aware, so evaluate changes to candidate construction separately and keep force out of this screen. The hand-picked and correlated sample limits what the zero observed misses establish. The skip counts come from a simulation. Compile-time impact still needs measurement.

For the next tuning pass, start with the fixed eight-unit threshold and record its decisions while still emitting both objects. Measure missed bytes, wins, wall time, and peak memory per independent benchmark. Add finer features only where the missed cases justify them. Useful measurements are surviving helper calls and arguments, live-out stack slots, and the number of values crossing the new dispatch. Compare those against machine-level size for paired in-place and outlined examples. The early matching-run filter needs a separate experiment, with X8 as one control, because it runs before any post-cleanup TTI score exists.

When evaluating several candidates against the same baseline and target configuration, cache the baseline object size until a merge is accepted. Compute score deltas over the affected functions and any new helper, then cross-check against whole-module deltas. These changes would reduce repeated work for fixed selections and later for candidate search.

## SandboxIR and rollback

The driver already commits only after code generation reports a smaller object. It rewrites a cloned module, emits objects from disposable clones, and keeps the original module on rejection. LLVM 23.1.6 SandboxIR has `save()`, `revert()`, and `accept()` and can track changes issued through its API. This makes it worth testing as a replacement for the speculative rewrite clone. The current rewrite uses ordinary LLVM APIs to build and erase blocks and helper functions, and it runs Promote, SimplifyCFG, and InstCombine. Those edits need their own rollback coverage or isolation outside the transaction. The emission pass should still run on a disposable IR copy. [LLVM SandboxIR documentation](https://www.llvm.org/docs/SandboxIR.html)

Start with one in-place fixture and a transaction around supported edits. Check that rejecting a candidate restores the original printed IR and passes verification, and that accepting it yields the same output and text size as clone-based speculation. Measure transaction bookkeeping against cloning time and peak memory. Extend to outlining only once function creation, deletion, and cleanup have an explicit rollback design. This study measured the existing clone-based gate.

## Data and reproduction

[Raw trial records](TTI-COST-STATS.jsonl) contain every requested selector, aligner, IR counter, estimate, and object outcome. To reproduce them, place the original bitcode modules in `mergereg-spec2026/` and `mergereg-spec2026-followup/` under a writable work directory. The [sweep](experiments/tti-sweep.py) reads both historical manifests and builds the C examples with the LLVM passed to it. The [analysis script](experiments/tti-analysis.py) computes the decision and threshold counts.

```sh
python3 experiments/tti-sweep.py "$PWD" /path/to/mergereg /path/to/llvm-23/bin /path/to/work > /path/to/results.jsonl
python3 experiments/tti-analysis.py /path/to/results.jsonl
```

## Case-by-case results

Each cell gives **generic units / AArch64 units / text bytes saved** for a normal run. *No candidate* means the early run filter or alignment produced no merge. *Blocked* means the tool reported an invalid or unsupported selection. Forced results and diagnostic reasons are in the raw trial records.

### Worked examples

| Case | Module | LCS | Run-aware | Positional |
|---|---|---:|---:|---:|
| whole-functions | whole-functions | +10 / +10 / +12 | +10 / +10 / +12 | +10 / +10 / +12 |
| branch-arms | branch-arms | +12 / +13 / +32 | +12 / +13 / +32 | +12 / +13 / +32 |
| sequential | sequential | +12 / +12 / -80 | +12 / +12 / -80 | +12 / +12 / -80 |
| loop-regions | loop-regions | -13 / -13 / -164 | -13 / -13 / -164 | -13 / -13 / -164 |
| multiple-entries | multiple-entries | -23 / -23 / -176 | -23 / -23 / -176 | No candidate |
| mixed-granularity | mixed-granularity | -2 / -2 / -32 | -2 / -2 / -32 | -2 / -2 / -32 |

### Regression fixtures

| Case | Module | LCS | Run-aware | Positional |
|---|---|---:|---:|---:|
| diamond | regions | No candidate | No candidate | No candidate |
| sequential | regions | No candidate | No candidate | No candidate |
| whole | regions | No candidate | No candidate | No candidate |
| cross | regions | -15 / -15 / -164 | -15 / -15 / -164 | -15 / -15 / -164 |
| mixed | regions | No candidate | No candidate | No candidate |
| multi | regions | -23 / -23 / -176 | -23 / -23 / -176 | No candidate |
| partial-profit | regions | +4 / +4 / -24 | +4 / +4 / -24 | +4 / +4 / -24 |
| whole-profit | regions | +10 / +10 / +16 | +10 / +10 / +16 | +10 / +10 / +16 |
| invalid-disconnected | regions | Blocked | Blocked | Blocked |
| invalid-overlap | regions | Blocked | Blocked | Blocked |
| shift | alignment | No candidate | No candidate | No candidate |
| operand | alignment | No candidate | No candidate | No candidate |
| latch | loop-latch | -14 / -14 / -64 | -14 / -14 / -64 | -14 / -14 / -64 |
| latch-in-place | loop-latch | -2 / -2 / -48 | -2 / -2 / -48 | -2 / -2 / -48 |
| latch-entry-runs | loop-latch | -2 / -2 / -60 | -2 / -2 / -60 | -2 / -2 / -60 |

### First SPEC study

| Case | Module | LCS | Run-aware | Positional |
|---|---|---:|---:|---:|
| F1 | flac_fixed | +7 / +1 / +8 | +7 / +1 / +8 | +4 / 0 / +12 |
| F2 | flac_fixed | -12 / -15 / -124 | -12 / -15 / -124 | -13 / -14 / -88 |
| F3 | flac_lpc | -17 / -21 / -180 | -17 / -21 / -180 | -25 / -26 / -160 |
| F4 | flac_lpc | -7 / -10 / -136 | -7 / -10 / -136 | -18 / -19 / -144 |
| Z1 | zstd_decompress | -17 / -23 / -80 | -17 / -23 / -80 | -26 / -27 / -128 |
| Z2 | zstd_decompress | -13 / -19 / -36 | -13 / -19 / -36 | -23 / -24 / -112 |
| Z3 | zstd_decompress_block | Blocked | Blocked | Blocked |
| Z4 | zstd_decompress_block | Blocked | Blocked | Blocked |
| Z5 | zstd_fast | Blocked | Blocked | Blocked |
| S1 | sqlite3 | Blocked | Blocked | Blocked |
| S2 | sqlite3 | Blocked | Blocked | Blocked |
| S3 | sqlite3 | Blocked | Blocked | Blocked |
| W1 | flac_fixed | -1 / -14 / -80 | -1 / -14 / -80 | -6 / -14 / -36 |
| W2 | flac_lpc | Blocked | Blocked | Blocked |
| W3 | zstd_decompress | +6 / -2 / +68 | +6 / -2 / +68 | -3 / -5 / -4 |
| W4 | sqlite3 | -5 / -9 / -76 | -5 / -9 / -76 | No candidate |
| F5 | flac_fixed | +6 / 0 / +16 | +6 / 0 / +16 | +3 / -1 / +20 |
| F6 | flac_fixed | +3 / -1 / +4 | +3 / -1 / +4 | +1 / -2 / +4 |
| F7 | flac_fixed | +3 / -3 / -24 | +6 / 0 / -20 | +5 / 0 / -4 |
| F8 | flac_lpc | -17 / -21 / -152 | -17 / -21 / -152 | No candidate |
| Z6 | zstd_fast_pair | Blocked | Blocked | Blocked |
| S4 | sqlite3 | No candidate | No candidate | No candidate |
| S5 | sqlite3 | No candidate | No candidate | No candidate |

### Follow-up SPEC study

| Case | Module | LCS | Run-aware | Positional |
|---|---|---:|---:|---:|
| L1 | lbm | +62 / +47 / -192 | +62 / +47 / -192 | +62 / +47 / -192 |
| L2 | lbm | +55 / +38 / -304 | +55 / +38 / -304 | +55 / +38 / -304 |
| L3 | lbm | +43 / +27 / +112 | +43 / +27 / +112 | +19 / +3 / +16 |
| L4 | lbm | Blocked | Blocked | Blocked |
| L5 | lbm | -12 / -12 / -192 | -12 / -12 / -192 | -12 / -12 / -192 |
| X1 | xz_mf | -5 / -20 / -84 | -5 / -20 / -84 | -5 / -20 / -84 |
| X2 | xz_mf | -27 / -39 / -224 | -24 / -36 / -220 | -38 / -43 / -228 |
| X3 | xz_mf | +14 / +4 / -72 | +17 / +6 / -72 | -10 / -16 / -80 |
| X4 | xz_mf | -20 / -18 / -216 | -20 / -18 / -216 | -20 / -18 / -216 |
| X5 | xz_mf | -19 / -35 / -120 | -19 / -35 / -120 | -19 / -35 / -120 |
| A1 | abc_dfs | -40 / -44 / -256 | -40 / -44 / -256 | -40 / -44 / -256 |
| A2 | abc_dfs | -47 / -51 / -336 | -47 / -51 / -336 | -47 / -51 / -336 |
| A3 | abc_dfs | +9 / +4 / +8 | +9 / +4 / +8 | +9 / +4 / +8 |
| P1 | cpy_strings | -24 / -26 / -136 | -24 / -26 / -136 | -24 / -26 / -136 |
| P2 | cpy_strings | -19 / -21 / -36 | -19 / -21 / -36 | -19 / -21 / -36 |
| B1 | flac_bit | 0 / -2 / -60 | 0 / -2 / -60 | No candidate |
| B2 | flac_bit | -3 / -5 / -48 | -3 / -5 / -48 | -3 / -5 / -48 |
| B3 | flac_bit | +24 / +21 / -196 | +24 / +21 / -196 | +24 / +21 / -196 |
| B4 | flac_bit | +5 / +2 / -16 | +5 / +2 / -16 | +5 / +2 / -16 |
| T1 | astc_colors | +11 / 0 / -80 | +11 / -5 / -164 | -8 / -10 / -64 |
| T2 | astc_colors | +11 / 0 / -80 | +11 / -5 / -164 | -8 / -10 / -64 |
| T3 | astc_colors | -6 / -14 / -44 | -7 / -16 / -92 | -8 / -10 / -20 |
| T4 | astc_colors | +7 / -2 / -8 | 0 / -10 / -40 | -8 / -11 / -8 |
| T5 | astc_weights | +6 / +2 / +28 | +6 / +2 / +28 | +6 / +2 / +28 |
| T6 | astc_weights | -19 / -48 / -244 | -16 / -27 / -220 | -22 / -20 / -184 |
| A4 | abc_dfs | +9 / +4 / +8 | +9 / +4 / +8 | +9 / +4 / +8 |
| A5 | abc_dfs | +8 / +3 / -32 | +8 / +3 / -32 | +8 / +3 / -32 |
| B5 | flac_bit | +24 / +15 / -308 | +24 / +15 / -308 | +24 / +15 / -308 |
| B6 | flac_bit | +30 / +23 / -260 | +30 / +23 / -260 | +30 / +23 / -260 |
| B7 | flac_bit | Blocked | Blocked | Blocked |
| X6 | xz_dec | No candidate | No candidate | No candidate |
| X7 | xz_dec | -34 / -19 / -144 | -34 / -19 / -144 | -34 / -19 / -144 |
| P3 | cpy_strings | Blocked | Blocked | Blocked |
| P4 | cpy_long | -8 / -8 / -20 | -8 / -8 / -20 | -8 / -8 / -20 |
| P5 | cpy_long | -6 / -5 / +20 | -6 / -5 / +20 | -6 / -5 / +20 |
| P6 | cpy_unicode | Blocked | Blocked | Blocked |
| N1 | nab_prm | No candidate | No candidate | No candidate |
| N2 | nab_prm | -7 / -7 / +60 | -7 / -7 / +60 | -7 / -7 / +60 |
| Q1 | fish_end | Blocked | Blocked | Blocked |
| Q2 | fish_end | Blocked | Blocked | Blocked |
| J1 | flight_table | -23 / -24 / -204 | -23 / -24 / -204 | No candidate |
| J2 | flight_table | -22 / -23 / -244 | -22 / -23 / -244 | No candidate |
| J3 | flight_mat | Blocked | Blocked | Blocked |
| L6 | lbm | Blocked | Blocked | Blocked |
| L7 | lbm | No candidate | No candidate | No candidate |
| T7 | astc_weights | +1 / -3 / -28 | +1 / -3 / -28 | +1 / -3 / -28 |
| T8 | astc_weights | +17 / +10 / +88 | +17 / +10 / +88 | +17 / +10 / +88 |
| T9 | astc_weights | +12 / +5 / +16 | +12 / +5 / +16 | +12 / +5 / +16 |
| A6 | abc_dfs | +9 / +4 / +8 | +9 / +4 / +8 | +9 / +4 / +8 |
| A7 | abc_dfs | -8 / -10 / -20 | -8 / -10 / -20 | -8 / -10 / -20 |
| B8 | flac_bit | Blocked | Blocked | Blocked |
| B9 | flac_channels | -11 / -13 / -116 | -11 / -13 / -116 | -24 / -26 / -176 |
| B10 | flac_channels | -11 / -12 / -116 | -11 / -12 / -116 | -11 / -12 / -116 |
| X8 | xz_dec | No candidate | No candidate | No candidate |
| X9 | xz_dec | No candidate | No candidate | No candidate |
| N3 | nab_prm | -7 / -7 / +60 | -7 / -7 / +60 | -7 / -7 / +60 |
| W5 | lbm | Blocked | Blocked | Blocked |
| W6 | abc_dfs | +32 / +17 / +44 | +32 / +17 / +44 | +19 / +9 / -44 |
| W7 | abc_dfs | +65 / +36 / -28 | +68 / +37 / -48 | +62 / +36 / +28 |
| W8 | abc_dfs | +27 / +11 / +4 | +27 / +11 / +4 | +20 / +7 / -144 |
