# Manual region merging study on SPEC CPU 2026

27 November 2026

The [alignment follow-up](SPEC2026-ALIGNMENT-STUDY.md) reruns these selections with operand and control-flow counters. It also checks the repair for the shared-operand dominance failure documented below.

The strongest follow-up is sharing loop bodies reached through different switch cases. FLAC's order-3 and order-4 residual loops came within **12 bytes of breaking even** on AArch64, and the same function has four related order-specific loops that could share code in a group. Zstandard also has three copies of a two-copy loop inside one function. Those copies have nearly identical instructions, but the prototype rejects their parent function's calling convention. Both families give concrete targets for improving the transformation before automating discovery.

None of the 19 hand-selected region pairs reduced AArch64 text size with the current prototype. One of four whole-function controls did reduce text size, by 68 bytes. The sample is deliberately biased toward visible duplication and structurally different opportunities. It supports design choices and regression cases, with no estimate of opportunity frequency across SPEC.

## Sampling and measurement

I used the licensed local SPEC CPU 2026 v1.0.1 installation and compiled seven translation units in the AArch64 Linux VM with Ubuntu Clang 19.1.1 at `-Os`. The sample was translation-unit bitcode before LTO, with the benchmark build's preprocessing options. The SQLite amalgamation counts as a single unit. The two Zstandard compressor units were also linked at the IR level for one cross-unit trial. [SPEC CPU 2026](https://www.spec.org/cpu2026/)

| Benchmark | Translation units | Defined functions in the original bitcode |
| --- | --- | ---: |
| 777.zstd_r | `zstd_decompress.c`, `zstd_decompress_block.c`, `zstd_fast.c`, `zstd_double_fast.c` | 106 |
| 817.flac_s | `fixed.c`, `lpc.c` | 30 |
| 708.sqlite_r | `sqlite3.c` | 1,341 |
| **Total** | **7** | **1,477** |

I chose library paths and interpreter handlers by function name, read their LLVM IR, and traced predecessors, loop backedges, and exits. This yielded 19 region pairs and four whole-function controls involving 20 distinct input function definitions. Some trials use alternate boundaries on the same family. The function count describes the input modules, and the 23 trials describe the manual inspection sample.

Each trial supplied exact regions to MergeReg built against LLVM 21.1.8. The tool generated AArch64 ELF objects and compared text-section bytes across the whole translation unit. Each candidate was tried with the normal profitability gate and with `--force`. Forced mode can retain additional short runs, which explains why some forced sizes differ from the size-gated estimates. LLVM's verifier checked the emitted IR. Native output comparisons were run separately for seven FLAC rewrites.

## Outcomes

| Outcome with the normal size gate | Region pairs | Whole-function controls |
| --- | ---: | ---: |
| Accepted | 0 | 1 |
| Generated a candidate that grew text | 9 | 1 |
| Screened out before code generation | 2 | 0 |
| Unsupported ABI or instruction | 7 | 1 |
| Generated helper failed verification | 1 | 1 |
| **Total** | **19** | **4** |

Eleven forced region trials emitted verifier-valid rewrites. All eleven increased text size, by **12 to 220 bytes**, with a median increase of **64 bytes**. Seven of those rewrites also passed native AArch64/Linux differential tests. The fixed-predictor tests exercised 1,940 input, length, and order combinations, comparing 744,960 bytes of residual and restored output per rewrite. The LPC tests made 600 calls per rewrite across full and partial windows and compared 51,600 output bytes. These focused checks covered FLAC only. The affected SPEC workloads were not run.

## Promising region families

### FLAC predictor loops in switch cases

In `FLAC__fixed_compute_residual`, the switch on prediction order leads to four separate loops for orders 1 through 4. The order-3 and order-4 bodies contain 18 and 22 IR instructions, including their PHIs and terminators. Both load current and previous samples, store a residual, advance an induction variable, and branch to the same exit or back to their own header. Their arithmetic and the number of history loads differ.

Selecting just the two bodies gave **4,796 → 4,808 bytes** with the normal gate. Adding the guard and preheader on both sides gave **4,796 → 4,824 bytes**. In the forced body-only trial, the enclosing function grew from 296 to 316 bytes. The emitted IR cycles through selector-dependent continuations inside the loop. A shared induction variable and latch, with the variant restricted to the differing loads and arithmetic, would directly target that overhead. Orders 1 through 4 are a natural multi-region test, and order-dependent loads must remain guarded.

The initial selector here is an LLVM `switch`. The order-3 and order-4 loops are partial regions in a single function, outside HyFM's whole-function pairing and HyBF's binary branch starting point.

### FLAC sequential windowing loops

Both loops in `FLAC__lpc_window_data_partial` can run in the same call. In each loop, the shared sequence loads and converts a sample, loads its window coefficient, multiplies, and stores. The second loop tracks a separate window position and carries an index into the following zero write. This is a useful test of per-invocation continuation and live-out handling.

The candidate grew the unit from **11,344 to 11,536 bytes**. Forced mode grew it to **11,564**. In the forced object the original routine grew from 156 to 192 bytes and gained a separate **180-byte helper**. An `llvm.umin` in the surrounding function prevents the current in-place path, even though it is outside the two selected bodies. This case motivates separating the legality of moving an instruction from the legality of leaving it in the caller. The two loops are sequential, so they are outside HyBF's alternative branch-arm model.

### Zstandard repeated copy loops and decoder reset

`ZSTD_execSequence` contains three related loops, `do.body12.i`, `do.body12.i125`, and `do.body12.i152`. Each has two loop-carried pointer PHIs, two 16-byte `llvm.memmove` calls, pointer increments, and a bound comparison. Their starting pointers, bounds, and exit destinations differ. The first loop can flow toward the second, and this family gives a direct three-region case with no need to generalize arithmetic. Its `fastcc` parent blocks trials in the current tool. Memory intrinsics also remain private in the current emitter, so supporting equivalent intrinsics in shared code matters for this family.

The reset prefix containing `@repStartValue` appears in `ZSTD_decompressBegin`, `ZSTD_decompressBegin_usingDict`, and `ZSTD_decompressBegin_usingDDict`. The two dictionary-form reset blocks contain 35 and 31 IR instructions, including matching field initialization, two `memset` calls, and a `memcpy`. Selecting those blocks grew text by **64 bytes**. The whole-function control over their two parents **saved 68 bytes**. Symbol sizes account for the full difference. Two original entry points totalled 592 bytes, and the resulting helper and two wrappers totalled 524 bytes. This is evidence that boundary placement can decide profitability. The accepted whole-function control is within HyFM's scope and gives a comparison point for a future three-way region merge.

### SQLite interpreter handlers

The `OP_Insert` and `OP_IdxInsert` paths reach `if.end3514` and `cond.end3964` from separate opcode switch cases. Both call `sqlite3BtreeInsert`, clear the cursor's cache status, and test the result. The table handler also clears deferred-move state and can run an update callback. Different continuations matter here, and a short common tail may be too small to offset a new dispatch. The actual function uses `fastcc`, so MergeReg did not reach code generation.

As a comparison, the NEXT and PREVIOUS calls at `if.then3047` and `if.then3070` are reached through opposite paths of a binary branch within one opcode handler. I treated that pair as potentially in HyBF's scope. Its two blocks have similar setup and result switches, but call different functions. Both attempts hit the parent ABI restriction. The public `sqlite3_bind_int64` and `sqlite3_bind_double` entry blocks show a separate negative case. Each has only a call to `vdbeUnbind`, a comparison, and a branch. Sharing that setup in forced mode added 104 bytes.

HyFM's implementation starts from whole-function pairs. HyBF starts from a conditional `BranchInst` and explores regions under its two arms. The distinctions here are based on those entry points and the inspected CFGs. A cross-function partial pair can still overlap a whole-function merge, as the Zstandard control demonstrates. The historical passes were not executed on this bitcode. [HyFM paper](https://doi.org/10.1145/3461648.3463852), [HyBF paper](https://doi.org/10.1145/3578360.3580267), [HyFM implementation](https://github.com/rcorcs/llvm-project/tree/hyfm11), [HyBF implementation](https://github.com/rcorcs/llvm-project/tree/cgo23-brfusion)

## Verifier failure in cross-function FLAC

The order-3 body of `FLAC__fixed_compute_residual` and its counterpart in `FLAC__fixed_restore_signal` share parts of the history loads and recurrence arithmetic. Restoration has an additional loop-carried value for the previously written sample. Both the partial-region trial and the whole-function control stopped at the verifier. A generated operand PHI named a load or arithmetic value defined in the shared block as an incoming value from an earlier predecessor. That definition cannot dominate the incoming edge.

The failure points to [shared operand construction](MergeReg.cpp#L612). When one variant uses a result produced earlier in the shared run and the other uses an incoming value, the two operands need to be combined after the shared definition is available. Keep the incoming value on its edge and make the variant-dependent choice inside the shared block. Use this pair as a correctness regression before relying on relaxed matching across differing def-use patterns.

## Implications for the transformation and future discovery

1. **Prioritize a shared loop latch and loop-carried SSA.** The closest new candidate already shares substantial code, and its size result is sensitive to where the selector is introduced. Compare body-only, guarded, and shared-latch variants on the same FLAC family.
2. **Separate caller legality from sharing legality.** `fastcc` accounts for all seven region trials rejected at the ABI check. Support for keeping supported intrinsics and calls in their original function would also let the sequential FLAC loops exercise an in-place rewrite. Preserve calling conventions and per-call contracts.
3. **Treat boundary selection as part of profitability.** The Zstandard block and whole-function trials went in opposite directions. Estimate live-in materialization, live-out transport, and whether variant dispatch runs once per entry or once per iteration. Keep the object-size gate for validation.
4. **Use families as a future discovery unit.** Switch cases and repeated compiler expansions suggest grouping structurally related bodies by their loop role and operation sequence, then testing two- and three-way sharing on several plausible boundaries. A cheap initial filter can reject tiny common prefixes like SQLite's binding setup. The manual findings motivate these rules without requiring a search implementation now.

## Trial inventory

Byte deltas are relative to the original object for that row. `ABI` denotes rejection at the parent ABI check. `Screened` means the early filter found no profitable run. `Verify` denotes a helper rejected by LLVM verification.

| ID | Left region | Right region | Normal delta or result | Forced delta or result |
| --- | --- | --- | ---: | ---: |
| F1 | `FLAC__fixed_compute_residual:for.body32` | same function, `for.body58` | +12 | +20 |
| F2 | `FLAC__fixed_compute_residual:for.body32` | `FLAC__fixed_restore_signal:for.body32` | Verify | Verify |
| F3 | `FLAC__lpc_window_data_partial:for.body` | same function, `for.body16` | +192 | +220 |
| F4 | `FLAC__lpc_window_data:for.body` | `FLAC__lpc_window_data_partial:for.body` | +164 | +164 |
| F5 | `FLAC__fixed_compute_residual:for.cond29.preheader,for.body32.preheader,for.body32` | same function, `for.cond55.preheader,for.body58.preheader,for.body58` | +28 | +12 |
| F6 | `FLAC__fixed_compute_residual:for.cond.preheader,for.body.preheader,for.body` | same function, `for.cond9.preheader,for.body12.preheader,for.body12` | +52 | +32 |
| F7 | `FLAC__fixed_restore_signal:for.cond29.preheader,for.body32.preheader,for.body32` | same function, `for.cond55.preheader,for.body58.preheader,for.body58` | +48 | +64 |
| F8 | `FLAC__lpc_window_data:for.body.preheader,for.body` | `FLAC__lpc_window_data_partial:for.body16.preheader,for.body16` | +164 | +188 |
| Z1 | `ZSTD_decompressBegin_usingDict:do.end13` | `ZSTD_decompressBegin_usingDDict:do.body5` | +64 | +44 |
| Z2 | `ZSTD_decompressBegin` | `ZSTD_decompressBegin_usingDict:do.end13` | +40 | +16 |
| Z3 | `ZSTD_execSequence:do.body12.i` | same function, `do.body12.i125` | ABI | ABI |
| Z4 | `ZSTD_execSequence:do.body12.i` | `ZSTD_execSequenceSplitLitBuffer:do.body12.i` | ABI | ABI |
| Z5 | `ZSTD_compressBlock_fast_noDict_generic:sw.bb.i532` | same function, `sw.bb.i567` | ABI | ABI |
| Z6 | `ZSTD_compressBlock_fast_noDict_generic:while.cond.i,while.body.i` | `ZSTD_compressBlock_doubleFast_noDict_generic:while.cond.i,while.body.i` | ABI | ABI |
| S1 | `sqlite3VdbeExec:if.end3514` | same function, `cond.end3964` | ABI | ABI |
| S2 | `sqlite3VdbeExec:if.then3047` | same function, `if.then3070` | ABI | ABI |
| S3 | `sqlite3VdbeMemFromBtree:sqlite3VdbeMemClearAndResize.exit` | `sqlite3VdbeMemClearAndResize:if.then` | ABI | ABI |
| S4 | `sqlite3_bind_int64:entry` | `sqlite3_bind_double:entry` | Screened | +104 |
| S5 | `sqlite3_reset:if.else` | `sqlite3_finalize:1` | Screened | +112 |
| W1 | `FLAC__fixed_compute_residual` | `FLAC__fixed_restore_signal` | Verify | Verify |
| W2 | `FLAC__lpc_window_data` | `FLAC__lpc_window_data_partial` | Unsupported `llvm.umin` | Unsupported `llvm.umin` |
| W3 | `ZSTD_decompressBegin_usingDict` | `ZSTD_decompressBegin_usingDDict` | −68 | +20 |
| W4 | `sqlite3BtreeNext` | `sqlite3BtreePrevious` | +80 | +248 |

### Reproducing a trial

Build the selected source from the benchmark's `src` directory. Use the `-D` and `-I` options from the corresponding [local baseline build logs](../func-exp/experiments/results-llvm23/2026/) and also `-pthread` for FLAC. The common compile flags were `-Os -std=c18 -fcommon -fno-strict-aliasing -fno-discard-value-names -Wno-error=implicit-function-declaration -Wno-error=int-conversion -DSPEC -DNDEBUG -DSPEC_LP64 -emit-llvm -c`. Clang 19.1.1 is important for matching the block names.

```sh
llvm-dis fixed.bc -o fixed.ll
mergereg fixed.bc \
  --left=FLAC__fixed_compute_residual:for.body32 \
  --right=FLAC__fixed_compute_residual:for.body58 \
  --size-target=aarch64-unknown-linux-gnu --force -o fixed-merged.ll
opt -passes=verify -disable-output fixed-merged.ll
llc -filetype=obj fixed-merged.ll -o fixed-merged.o
llvm-nm -S --radix=d fixed-merged.o
```

Use the LLVM 21 tools for the commands above. For Z6, link the two selected compressor bitcode files with `llvm-link` before applying MergeReg.
