# Standalone MergeReg on SPEC CPU 2026

Each new executable used only the MergeReg plugin at the end of LLVM 23.1.6 Full LTO on AArch64 Linux. Each executable with a standalone measurement passed the SPEC `test` workload. The baseline and reference columns use the archived controls from the previous comparison with the same toolchain and flags. No new build ran the reference passes.

MergeReg searches whole functions by opcode-count distance, conditional branch regions by local CFG structure, and general regions by instruction shingles. A candidate first goes through an affected-function object-size screen. The screen includes supported direct callers when whole-function wrapper removal can reach them. A complete-module object measurement gates each batch of survivors. The lowerer can share control flow and returns between fully matched blocks and removes the selector from a shared function when it becomes unused.

Values are linked `.text` bytes. A positive saving means that MergeReg produced smaller text. [Raw results](spec2026-standalone-results.jsonl)

| Benchmark | Stock Full LTO | Archived HyFM + HyBF | Standalone MergeReg | Bytes saved vs stock | Bytes saved vs HyFM + HyBF | Merges |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| ABC | 5,898,332 | 5,807,524 | 5,858,408 | 39,924 | -50,884 | 467 |
| ASTC | 174,492 | 174,008 | 173,660 | 832 | 348 | 28 |
| Zstandard | 201,932 | 198,104 | 199,540 | 2,392 | -1,436 | 59 |
| LBM | 6,668 | 6,660 | 6,652 | 16 | 8 | 1 |
| XZ | 78,412 | 78,768 | 78,000 | 412 | 768 | 19 |
| NAB | 56,648 | 55,820 | 56,564 | 84 | -744 | 10 |
| FLAC | 177,664 | 175,924 | 175,356 | 2,308 | 568 | 47 |
| **Total** | **6,594,148** | **6,496,808** | **6,548,180** | **45,968** | **-51,372** | **631** |

Standalone MergeReg saved 45,968 bytes against stock Full LTO. It beat the archived reference on ASTC, LBM, XZ, FLAC. The reference saved 97,340 bytes against stock. Standalone MergeReg’s linked text was 51,372 bytes larger than the archived reference across the 7 validated executables.

On ABC, standalone savings increased from 840 to 39,924 bytes compared with the earlier standalone batch run. ABC accounts for 50,884 bytes of the 51,372-byte aggregate gap to the archived reference. It used all nine full-module object trials and 2,994 of its 4,096 screening trials. The whole-function phase spent its three object trials in the first ranking round, so it never reranked the new shared bodies. The branch and general phases accepted 22 pairs that included a shared body created earlier in the pass.

The archived ABC reference logged 1,054 whole-function merges, including 270 that reused an earlier merged body, and 1,420 branch fusions. Comparing those accepted pairs against the standalone search would show how much of the gap comes from retrieval, rewrite coverage, and generated text cost.

## Accepted pairs by search phase

| Benchmark | Whole functions | Conditional branches | Any region |
| --- | ---: | ---: | ---: |
| ABC | 252 | 125 | 90 |
| ASTC | 8 | 8 | 12 |
| Zstandard | 17 | 15 | 27 |
| LBM | 0 | 0 | 1 |
| XZ | 11 | 5 | 3 |
| NAB | 2 | 3 | 5 |
| FLAC | 17 | 15 | 15 |

## ABC follow-up with whole-function reranking

The ABC follow-up refreshed the whole-function ranking after each accepted batch while trial budget remained. It used the same ABC command and budgets below. The standalone executable passed the SPEC `test` workload. [Follow-up results](spec2026-abc-whole-rerank-results.jsonl)

| ABC profile | Linked .text bytes | Bytes saved vs stock | Bytes above archived HyFM+HyBF |
| --- | ---: | ---: | ---: |
| Stock Full LTO | 5,898,332 | 0 | 90,808 |
| Archived HyFM+HyBF | 5,807,524 | 90,808 | 0 |
| Standalone MergeReg, earlier run | 5,858,408 | 39,924 | 50,884 |
| Standalone MergeReg, whole-function reranking | 5,857,804 | 40,528 | 50,280 |

Reranking saved another 604 bytes, closing 1.19% of the previous gap. Whole-function ranking rounds increased from one to three. The phase accepted 237 pairs, including 14 that reused a shared body from an earlier batch. The earlier run accepted 252 whole-function pairs with zero such reuses. The follow-up accepted 123 branch pairs and 90 general-region pairs.

## Exhaustive whole-function ranking follow-up

On ABC, rank-only Full LTO compared 7,081,966 compatible fingerprint pairs. The initial shortlist grew from 2,985 to 3,763 whole-function candidates. The linked text stayed at the stock size of 5,898,332 bytes and the SPEC `test` workload passed.

On FLAC, standalone MergeReg accepted 13 whole-function, 16 branch, and six general-region pairs at the default budgets. It passed the SPEC `test` workload and produced 175,836 bytes of linked text. The earlier bounded ranking produced 175,356 bytes. This ABC follow-up measured ranking coverage only.

## ABC follow-up with per-candidate attempts

Standalone MergeReg used two attempts per candidate and batches of up to 256 on LLVM 23.1.6 AArch64 Full LTO. The SPEC `test` workload passed. [Raw ABC result](spec2026-abc-per-candidate-results.jsonl)

| ABC profile | Linked .text bytes | Bytes saved vs stock | Bytes above archived HyFM+HyBF |
| --- | ---: | ---: | ---: |
| Stock Full LTO | 5,898,332 | 0 | 90,808 |
| Archived HyFM+HyBF | 5,807,524 | 90,808 | 0 |
| Standalone MergeReg, previous validated run | 5,857,804 | 40,528 | 50,280 |
| Standalone MergeReg, per-candidate attempts | 5,825,764 | 72,568 | 18,240 |

The new run saved an additional 32,040 bytes and closed 63.7% of the previous gap. It screened 450,622 pairs and ran 266 full-module object checks. It accepted 3,203 pairs, including 367 whole-function, 358 branch, and 2,478 general-region pairs. Ten accepted whole-function pairs reused a previously shared body. Sixty-seven accepted pairs included a partial region with more than 32 blocks. The largest selected partial region had 185 blocks. The build took about 20 hours and 37 minutes.

```sh
python3 experiments/lto/run-spec2026.py \
  --spec-root /path/to/installed/spec2026 \
  --llvm-bin /usr/lib/llvm-23/bin \
  --plugin build/MergeRegLTO.so \
  --work /path/to/new/standalone-abc-results \
  --size test --profile mergereg \
  --attempts-per-candidate 2 --batch-size 256 729.abc_r
```

The [ABC gap audit](SPEC2026-ABC-GAP.md) compares archived HyFM pairs and HyBF parents with the standalone run and measures selected missed pairs with native MergeReg replays.

## Reproduce the earlier fixed-budget runs

These commands use the earlier runner and fixed-budget implementation.

Pass only the MergeReg plugin to the [SPEC runner](README.md). The six smaller workloads used the default budgets. ABC used `--screen-trials 4096 --ir-trials 2048 --batch-size 96 --object-trials 9`.

```sh
python3 experiments/lto/run-spec2026.py \
  --spec-root /path/to/installed/spec2026 \
  --llvm-bin /usr/lib/llvm-23/bin \
  --plugin build/MergeRegLTO.so \
  --work /path/to/new/standalone-results \
  --size test --profile mergereg \
  731.astcenc_r 777.zstd_r 782.lbm_r 801.xz_s 816.nab_s 817.flac_s

python3 experiments/lto/run-spec2026.py \
  --spec-root /path/to/installed/spec2026 \
  --llvm-bin /usr/lib/llvm-23/bin \
  --plugin build/MergeRegLTO.so \
  --work /path/to/new/standalone-abc-results \
  --size test --profile mergereg \
  --screen-trials 4096 --ir-trials 2048 --batch-size 96 --object-trials 9 \
  729.abc_r
```
