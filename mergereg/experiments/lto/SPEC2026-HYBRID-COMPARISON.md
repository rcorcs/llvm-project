# HyFM, HyBF, and MergeReg on SPEC CPU 2026

All 35 builds passed the SPEC `test` workload. Every profile used LLVM, Clang, and lld 23.1.6 on AArch64 Linux with `-Os -flto=full` and `--lto-O2`. The stock Full LTO profile loaded zero research plugins. Each experimental pass ran at the end of the Full LTO optimizer. The combined profile ran HyFM before HyBF. [Setup and source provenance](README.md)

## Linked text reduction

The four experimental columns show bytes saved from stock linked ELF `.text`, with the percentage of the stock size in parentheses. Negative savings mean growth. The total percentage uses the sum of the stock sizes. [Per-run sizes and validation records](spec2026-hybrid-results.jsonl)

| Benchmark | Stock Full LTO (bytes) | HyFM | HyBF | HyFM → HyBF | MergeReg |
| --- | ---: | ---: | ---: | ---: | ---: |
| ABC (`729.abc_r`) | 5,898,332 | 51,928 (0.880%) | 31,656 (0.537%) | 90,668 (1.537%) | 64 (0.001%) |
| ASTC (`731.astcenc_r`) | 174,492 | -116 (-0.066%) | 540 (0.309%) | 484 (0.277%) | 0 |
| Zstandard (`777.zstd_r`) | 201,932 | 1,088 (0.539%) | 3,072 (1.521%) | 3,828 (1.896%) | 4 (0.002%) |
| LBM (`782.lbm_r`) | 6,668 | 8 (0.120%) | 0 | 8 (0.120%) | 16 (0.240%) |
| XZ (`801.xz_s`) | 78,412 | -700 (-0.893%) | 328 (0.418%) | -348 (-0.444%) | 0 |
| NAB (`816.nab_s`) | 56,648 | 664 (1.172%) | -56 (-0.099%) | 828 (1.462%) | 0 |
| FLAC (`817.flac_s`) | 177,664 | -228 (-0.128%) | 2,104 (1.184%) | 1,788 (1.006%) | 0 |
| **Total** | **6,594,148** | **52,644 (0.798%)** | **37,644 (0.571%)** | **97,256 (1.475%)** | **84 (0.001%)** |

The combination saved the most text overall and led on ABC, Zstandard, and NAB. HyBF alone led on ASTC, XZ, and FLAC. MergeReg led on LBM and accepted one merge each on ABC, Zstandard, and LBM. It uses its existing limit of one accepted merge per Full LTO module, while the ported passes can accept multiple profitable transformations.

ABC accounts for 90,668 of the combination's 97,256 saved bytes. Across the other six benchmarks, the combination saved 6,588 bytes and HyBF alone saved 5,988 bytes. ABC's plugin timings were 15.2 seconds for HyFM, 137.5 seconds for HyBF, 148.3 seconds for the combination, and 81.3 seconds for MergeReg. The timings are single observations from builds that shared the VM.

The port rejected trials with incomplete PHI input mappings and restricted shared instructions to flags valid on both paths. A preliminary ABC HyFM build failed the output check before those changes. The final measurements use the hardened port and validated binaries.

## Reproduce

From the MergeReg directory, build both plugins using the LLVM 23.1.6 setup, then run the same seven SPEC workloads.

```sh
python3 experiments/lto/run-spec2026.py \
  --spec-root /path/to/installed/spec2026 \
  --llvm-bin /usr/lib/llvm-23/bin \
  --plugin build/MergeRegLTO.so \
  --hybrid-plugin build/experiments/lto/comparators/HybridMergingLTO.so \
  --work /path/to/new/comparison-results \
  --size test --keep-going \
  729.abc_r 731.astcenc_r 777.zstd_r 782.lbm_r 801.xz_s 816.nab_s 817.flac_s
```
