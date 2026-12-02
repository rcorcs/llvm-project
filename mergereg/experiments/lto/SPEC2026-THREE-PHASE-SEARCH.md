# Three-phase MergeReg on SPEC CPU 2026

This report archives the earlier additive experiment. The current runner uses standalone MergeReg for new MergeReg measurements, and the additive profile has been removed.

All seven workloads passed the SPEC `test` validator in the configurations below. The toolchain was LLVM, Clang, and lld 23.1.6 on AArch64 Linux, using `-Os -flto=full` and `--lto-O2`. The stock controls come from the previous comparison with the same toolchain and flags. HyFM + HyBF was rebuilt for this study.

Standalone MergeReg uses the shared rewrite engine for all three phases. It ranks whole functions using HyFM's opcode-count distance, searches local conditional arms and nested regions, then uses shingle retrieval for general pairs. Whole-function trials can redirect supported direct callers and remove dead local wrappers. The additive profile runs the actual HyFM and HyBF implementations first, then runs only MergeReg's general-region phase.

## Linked text sizes

All sizes are in bytes. Same-link object savings compare the exact IR immediately before and after MergeReg in the additive link. Independently linked controls and previews differ slightly on ABC, FLAC, and XZ. The same-link measurements isolate MergeReg's contribution. [Raw records](spec2026-three-phase-results.jsonl)

| Benchmark | Stock Full LTO | Standalone MergeReg | HyFM + HyBF | HyFM + HyBF + MergeReg | Extra linked bytes saved | Same-link object bytes saved | Added merges |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| ABC (`729.abc_r`) | 5,898,332 | 5,898,220 | 5,807,524 | 5,807,364 | 160 | 188 | 5 |
| ASTC (`731.astcenc_r`) | 174,492 | 174,428 | 174,008 | 173,868 | 140 | 140 | 3 |
| Zstandard (`777.zstd_r`) | 201,932 | 201,640 | 198,104 | 197,968 | 136 | 136 | 1 |
| LBM (`782.lbm_r`) | 6,668 | 6,652 | 6,660 | 6,652 | 8 | 8 | 1 |
| XZ (`801.xz_s`) | 78,412 | 78,136 | 78,768 | 78,724 | 44 | 48 | 1 |
| NAB (`816.nab_s`) | 56,648 | 56,632 | 55,820 | 55,808 | 12 | 12 | 1 |
| FLAC (`817.flac_s`) | 177,664 | 176,788 | 175,924 | 175,256 | 668 | 624 | 6 |
| **Total** | **6,594,148** | **6,592,496** | **6,496,808** | **6,495,640** | **1,168** | **1,156** | **18** |

The additive profile saved **1,168 extra linked bytes** (0.018% relative to HyFM + HyBF). It accepted 18 additional region merges. Those edits saved 1,156 object-text bytes measured against their own pre-MergeReg IR.

FLAC contributed six of the added merges. Zstandard's extra pass shared two six-block regions in its double-fast dictionary matchers. Standalone MergeReg produced the smallest XZ among the tested profiles and tied the additive profile on LBM.

On ABC, the fresh reference logs reported 1,054 HyFM function merges and 1,420 HyBF branch fusions. Standalone MergeReg saved 112 bytes with individual trials and 840 bytes in a separate batched run that committed 16 general-region pairs. Those numbers measure the gap in work actually found and applied. The specialized reference passes also use different lowering and boundary construction, including branch-region replication.

Early batches masked useful candidates. On FLAC, testing eight-pair batches with six object trials produced no saving. Individual trials with the deeper budget saved 876 bytes in the standalone link. The default now measures each candidate individually and keeps the current emitted object size as its baseline. Batching remains available for groups with net savings.

## Reproduce

Use the two plugins described in the [Full LTO setup](README.md). The six smaller benchmarks used up to 12 object trials. Use a fresh output directory, replace the benchmark list with `729.abc_r`, and add `--object-trials 6` to reproduce the measured ABC builds. Both used `--ir-trials 192 --batch-size 1 --rounds 4`.

```sh
python3 experiments/lto/run-spec2026.py \
  --spec-root /path/to/installed/spec2026 \
  --llvm-bin /usr/lib/llvm-23/bin \
  --plugin build/MergeRegLTO.so \
  --hybrid-plugin build/experiments/lto/comparators/HybridMergingLTO.so \
  --work /path/to/new/comparison-results \
  --size test --keep-going \
  --profile mergereg --profile hyfm-hybf --profile hyfm-hybf-mergereg \
  731.astcenc_r 777.zstd_r 782.lbm_r 801.xz_s 816.nab_s 817.flac_s
```
