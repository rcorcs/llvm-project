# Expanded manual study of region merging on SPEC CPU 2026

27 November 2026

Seven of 51 partial-region selections passed the ordinary AArch64 text-size gate. The strongest case shared velocity calculation across LBM's file writer and checker and saved **128 bytes** with LCS or run-aware alignment. Two ASTC weight-error loops with a common latch saved **88 bytes**. Three ABC selections found the same traversal-table setup in four different graph walkers and saved **8 bytes** each. The seven accepted trials include alternate boundaries and overlapping pairs, so their savings apply individually.

## Scope and method

The sample comes from SPEC CPU 2026 v1.0.1 on AArch64 Linux. I compiled 20 translation units from nine benchmarks with Clang 19.1.1, using the archived benchmark build's preprocessing and `-Os` settings. I omitted the LTO option and used `-emit-llvm -c -fno-discard-value-names` for inspection. I linked the CPython bytes and bytearray units at IR level for their cross-unit comparisons. The original 20 units contained 1,002 defined functions. I traced the cases from the IR by function and block name, consulting source code for the operation and control-flow context. The trial manifest names 43 distinct function definitions across 15 measurement modules. This is a purposefully sampled study, so the acceptance count describes the trials rather than the benchmark suite.

| Benchmark | Units compiled | Defined functions | Manual trials | Accepted partial regions |
| --- | ---: | ---: | ---: | ---: |
| 706.stockfish_r | 1 | 76 | 2 | 0 |
| 714.cpython_r | 4 | 645 | 6 | 0 |
| 729.abc_r | 2 | 91 | 10 | 3 |
| 731.astcenc_r | 3 | 19 | 9 | 3 |
| 748.flightdm_r | 2 | 81 | 3 | 0 |
| 782.lbm_r | 1 | 13 | 8 | 1 |
| 801.xz_s | 4 | 31 | 9 | 0 |
| 816.nab_s | 1 | 13 | 3 | 0 |
| 817.flac_s | 2 | 33 | 10 | 0 |
| **Total** | **20** | **1,002** | **60** | **7** |

The 60 selections include nine whole-function controls. Each ran with positional, LCS, and run-aware alignment, both normally and with `--force`, for **360 runs and 280 measured candidates**. MergeReg used LLVM 21.1.8 with `--share-loop-latch` and AArch64 ELF object text as the final size metric. Forced runs expose candidates behind the early filter and can change which instruction runs survive. A separate scratch build ran the same cleanup on the original selected parent functions to check whether cleanup alone could explain the savings. The [raw data](SPEC2026-MANUAL-FOLLOWUP-STATS.jsonl) contains all exact selectors, per-pair statistics, and control outcomes.

| Normal outcome on 60 selections | Positional | LCS | Run-aware |
| --- | ---: | ---: | ---: |
| Accepted partial region | 7 | 7 | 7 |
| Accepted whole-function control | 4 | 5 | 5 |
| Rejected by object size | 31 | 33 | 33 |
| No run passed the early filter | 8 | 5 | 5 |
| Unsupported instruction, ABI, or surrounding CFG | 9 | 9 | 9 |
| Disconnected selection | 1 | 1 | 1 |

## Accepted partial-region candidates

The numbers below are bytes saved versus the original translation unit. The three aligners accepted the same seven partial selections. The cleanup-only control saved zero bytes in each.

| Case | Selected operation | Original text | Positional | LCS | Run-aware | LCS savings with latch sharing disabled |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| L3 | LBM velocity calculation in file writer and checker | 7,092 B | 32 B | **128 B** | **128 B** | 128 B |
| T5 | ASTC one-plane weight-error loops for two interpolation methods | 11,828 B | 28 B | 28 B | 28 B | −16 B |
| T8 | ASTC two-plane weight-error loops for two interpolation methods | 11,828 B | **88 B** | **88 B** | **88 B** | −68 B |
| T9 | Same ASTC two-plane loops with guards and preheaders | 11,828 B | 16 B | 16 B | 16 B | −128 B |
| A3 | ABC table setup in reverse and sequential reverse DFS | 36,612 B | 8 B | 8 B | 8 B | −16 B |
| A4 | ABC table setup in DFS2 and reverse DFS | 36,612 B | 8 B | 8 B | 8 B | −16 B |
| A6 | ABC table setup in DFS and sequential reverse DFS | 36,612 B | 8 B | 8 B | 8 B | −16 B |

### LBM shared velocity calculation across functions

`LBM_storeVelocityField:for.body6` and `LBM_compareVelocityField:for.body6` compute density and velocity from the same 19 cell distributions and then diverge into formatting and comparison. LCS emitted 88 instruction pairs once, with 61 sharing all remapped operands and 30 operand positions requiring a choice. At the object level, the two caller symbols shrank from **1,288 to 824 bytes combined**, and the new helper used **336 bytes**. That accounts for the full 128-byte reduction. The whole-function control W5 reached an unsupported floating-point intrinsic later in the checker.

The obstacle-update blocks in the BGK and TRT collision routines provide a second data point in the same module. L1 shared all 77 matched IR instructions without an operand choice. The two callers shrank by 72 bytes and the helper cost 256, so the object **grew by 184 bytes**. These two pairs show why the first estimate must account for the code actually removed at each site and the outlined helper's cost. Adding L3's preheaders in L6 created a multi-entry selection that failed the prototype's surrounding CFG check.

### ASTC vector accumulation in one and two planes

The two selected loops in each weight-error function differ in how they interpolate weights. They share index advancement and the floating-point error accumulation. T8 shares **36 instructions**, including the common latch, and pairs the integer induction value and the vector accumulator. Two variant dispatches remain around the plane-specific interpolation calls. Without the latch optimization, the T8 candidate added 68 bytes. With it, the candidate saved 88 bytes, a **156-byte swing** relative to the earlier candidate.

The tested boundaries matter. Adding guards and preheaders in two-plane T9 reduced the saving from 88 to 16 bytes. The analogous one-plane T7 changed T5's 28-byte saving into 28 bytes of growth. These loops lie on alternative paths of a binary condition. They are potentially within HyBF's candidate scope and are a direct test of the shared-latch lowering on non-FLAC code.

### ABC traversal setup shared by four walkers

In `Abc_NtkDfs`, `Abc_NtkDfs2`, `Abc_NtkDfsReverse`, and `Abc_NtkDfsSeqReverse`, the same inlined preparation grows and fills a traversal-ID table. A3, A4, and A6 select the six-block setup from different pairs of walkers. Normal LCS shared 19 instructions and one loop-carried induction value per trial. Selecting only the trailing fill in A7 grew the object by 20 bytes. Pulling the function-entry check into A5 also grew the normal LCS candidate by 32 bytes. All four walkers form a concrete multi-region case.

These partial pairs cross function boundaries, and some enclosing functions also have profitable whole-function merges. W6 saved 44 bytes with LCS or run-aware, W7 saved 32 bytes with positional, and W8 saved 8 bytes with LCS or run-aware. Whole and partial selections therefore compete for some of the same code. Comparisons with HyFM and HyBF use their documented candidate scope and the inspected CFGs.

## Other opportunities and blockers

| Case | Observation | Implication |
| --- | --- | --- |
| X6, X8, X9 | Forced XZ decoder-state selections saved 20, 24, and 24 bytes with LCS. The normal early filter screened each of them. Each LCS rewrite shared one instruction. The blocks chosen for X6 and X9 each start with 17 PHIs. Cleanup alone grew the decoder object by 60 bytes. | CFG and code-layout effects merit closer inspection alongside the shared code. |
| B4 | The FLAC 32-bit and 64-bit UTF-8 writers share a long bit-buffer update. The closest normal result still grew by 16 bytes. Broader selections B5 and B6 made the candidates much larger. | Similar inlined copies can carry enough distinct live values and exit state to erase their savings. |
| P1, P2 | CPython bytes and bytearray replacement use analogous loops from the same implementation family. Their normal LCS candidates grew by 144 and 40 bytes. | Cross-unit matching can find real duplication while the helper ABI still makes the rewrite unattractive. |
| P5 | The two whole unsigned-integer constructors saved 20 bytes under the normal gate. LLVM's stock `mergefunc` also folded the duplicate constructors into a common implementation through `PyLong_FromSize_t`. | Useful control for the measurement pipeline and ordinary identical-function folding. |
| N2, N3 | Two NAB format-writer whole-function pairs saved 60 bytes each. N1's shared newline setup did not pass the early filter. | Larger entry-point boundaries can expose savings when the common region alone is too small. |
| L4, P6, J3, Q1/Q2 | LBM's sequential inlet/outlet loops hit floating-point intrinsics. CPython's Unicode-width variants hit `fastcc`. JSBSim's matrix methods hit the parameter-attribute restriction. Stockfish's chosen endgame cases hit unsupported intrinsics. | Future legality work has several real cases. The CLI's rejection reason is part of the trial record. |

## Design implications

1. **Measure the outlined call boundary as part of the candidate.** LBM's L1 and L3 had similarly large shared IR blocks but opposite size outcomes. Separate caller savings, live-value transport, and helper text in the estimate.
2. **Treat the loop body and its setup as distinct boundary choices.** Sharing state and a latch changed several rejected loops into accepted ones. Including guards sometimes weakened the same body merge. ASTC T8/T9 and ABC A3/A5 are paired boundary tests.
3. **Keep whole-function and partial opportunities in the same profitability comparison.** Their savings can overlap, as in ABC. L3 is a high-value partial case where the current whole-function procedure cannot get through legality.
4. **Keep an explicit short-run test for switch-heavy CFGs.** XZ's results warrant targeted validation of the affected paths before changing the normal filter. They are best understood as layout-sensitive cases for now.

## Verification and reproduction

LLVM verified every emitted candidate accepted by MergeReg or produced under `--force`. Native AArch64/Linux checks matched for all three L3 aligners, including stdout and SHA-256 digests of both ASCII and binary velocity files. Nine ASTC checks matched 256 floating-point output rows each, covering interpolation counts from one through four in the one- and two-plane routines. Each of the three forced XZ LCS candidates decoded 144 stream and buffer-size combinations byte for byte, exercising input and output buffers as small as one byte. Those tests compared decoded streams and did not measure individual block coverage. The ABC results are object-size and verifier measurements. Full SPEC workloads were outside this study.

```sh
build/mergereg lbm.bc \
  --left=LBM_storeVelocityField:for.body6 \
  --right=LBM_compareVelocityField:for.body6 \
  --alignment=lcs --share-loop-latch --merge-stats \
  --size-target=aarch64-unknown-linux-gnu -o lbm-merged.ll
opt -passes=verify -disable-output lbm-merged.ll
```

Use the [archived baseline make logs](../func-exp/experiments/results-llvm23/2026/) to reproduce the per-unit preprocessor and include settings. The [earlier manual study](SPEC2026-MANUAL-STUDY.md) documents the common compilation method and criteria for comparing against historical candidate scopes.
