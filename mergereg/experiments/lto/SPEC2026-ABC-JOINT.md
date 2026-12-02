# Joint merging on archived ABC function groups

The replay starts from the same optimized stock LLVM 23.1.6 AArch64 Full LTO bitcode as the [ABC gap audit](SPEC2026-ABC-GAP.md). It takes the 99 triplets and 42 quartets reconstructed from the archived HyFM helper lineage. Each group uses the original functions from stock IR, and each experiment starts from the same stock state. The comparators come from MergeReg's current pairwise implementation. The prototype is a standalone experiment and adds no candidate discovery or scheduling to the LTO pass.

## Comparison

- **Joint.** Group basic blocks greedily in archive leaf order. Align each added block to the existing instruction columns using the existing LCS aligner, retaining gaps for inactive variants. Emit contiguous runs for the variants that share them, including runs shared by subsets. Lower the whole group to a single helper with one variant tag. Reuse MergeReg's legality, simplification, and wrapper cleanup. This prototype requires a common return type and compatible code-generation attributes.
- **Pairwise.** Enumerate pairs and both orders of their operands, then enumerate all subsequent profitable steps, including independent first-stage pairs in a quartet. A merged helper replaces its two inputs. At every step, use MergeReg's CFG-sharing lowering first and fall back to the conservative lowering if it fails to rewrite or reduce text. The baseline is the smallest reachable state, including intermediate states that merge only part of the group.
- **Gate.** Use the same AArch64 object emitter and require strictly smaller text. The archive-wide comparison uses a common scoped module for both approaches, containing the group and the direct callers included by MergeReg's screening policy. This scope also holds constant across the steps within a pairwise order. For two groups with COMDAT members, the replay used a projection that preserved the affected COMDAT groups. Selected complete-module runs check the joint rewrite and replay the scoped winning sequence using the same gate. Those runs verify the recorded sequence rather than exhaustively ranking every order again on the full module.

The joint emitter passed a differential test with four variants containing loops, conditional paths, and switches. LLVM verified the transformed IR and all 465 output rows matched under `lli`. The existing region-merging and Full LTO tests passed after the shared scope-cloning refactor. The ABC measurements are native object text. They leave linked benchmark size and ABC workload validation open for a future combined run.

## Outcomes

| Archived group size | Joint saved more | Pairwise saved more | Profitable tie | Neither passed | No joint rewrite | Scope unavailable | Total |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Triplets | 39 | 29 | 0 | 7 | 24 | 0 | 99 |
| Quartets | 31 | 6 | 0 | 3 | 2 | 0 | 42 |
| Total | 70 | 35 | 0 | 10 | 26 | 0 | 141 |

For groups with a measurable joint rewrite, the table compares reductions after the gate. A size-rejected strategy contributes zero saved bytes. The raw records retain its proposed size. Pairwise replay evaluated 11,467 lowering trials. Its best order merged every member in 60 of the 70 groups won by joint merging. The other ten joint wins beat a pairwise path that merged part of the group.

Of the 26 groups without a joint rewrite, 14 failed the prototype's common-return-type or code-generation attribute check. The existing function or call legality checks blocked the other 12. Pairwise replay saved bytes in 14 of these 26 groups. Each result is isolated on stock IR, so the deltas cannot be added to predict linked ABC size.

## Complete ABC objects

The stock AArch64 object baseline was 5,893,348 text bytes.

| Archive group | Functions | Joint bytes saved | Pairwise bytes saved | Joint advantage |
| ---: | --- | ---: | ---: | ---: |
| 122 | `Bac_ObjAlloc.10052` + `Bac_ObjAlloc.9982` + `Bac_ObjAlloc.9977` | 980 | 764 | +216 |
| 292 | `Gia_ManAppendObj.27040` + `Gia_ManAppendObj.26888` + `Gia_ManAppendObj.26825` + `Gia_ManAppendObj.26767` | 1,068 | 820 | +248 |

## All scoped joint wins

IDs refer to the final merge in each archived HyFM group.

| Archive group | Functions | Joint bytes saved | Best pairwise bytes saved | Joint advantage |
| ---: | --- | ---: | ---: | ---: |
| 286 | `Gia_ManAppendObj.27658` + `Gia_ManAppendObj.27475` + `Gia_ManAppendObj.27450` + `Gia_ManAppendObj.27388` | 1,128 | 768 | +360 |
| 304 | `Gia_ManAppendObj.25922` + `Gia_ManAppendObj.25913` + `Gia_ManAppendObj.25878` + `Gia_ManAppendObj.25812` | 1,160 | 804 | +356 |
| 310 | `Gia_ManAppendObj.24125` + `Gia_ManAppendObj.24113` + `Gia_ManAppendObj.24100` + `Gia_ManAppendObj.24029` | 1,168 | 828 | +340 |
| 325 | `Gia_ManAppendObj.21664` + `Gia_ManAppendObj.21647` + `Gia_ManAppendObj.16553` + `Gia_ManAppendObj.16247` | 1,160 | 820 | +340 |
| 313 | `Gia_ManAppendObj.23976` + `Gia_ManAppendObj.23935` + `Gia_ManAppendObj.23914` + `Gia_ManAppendObj.23831` | 1,156 | 820 | +336 |
| 334 | `Gia_ManAppendObj.9580` + `Gia_ManAppendObj.9252` + `Gia_ManAppendObj.7909` + `Gia_ManAppendObj.7827` | 1,120 | 812 | +308 |
| 343 | `Gia_ManAppendObj.761` + `Gia_ManAppendObj.450` + `Gia_ManAppendObj.408` + `Gia_ManAppendObj` | 1,140 | 840 | +300 |
| 274 | `Gia_ManAppendObj.28760` + `_ZL16Gia_ManAppendObjP10Gia_Man_t_.28604` + `_ZL16Gia_ManAppendObjP10Gia_Man_t_` + `Gia_ManAppendObj.28385` | 1,132 | 836 | +296 |
| 337 | `Gia_ManAppendObj.5145` + `Gia_ManAppendObj.4474` + `Gia_ManAppendObj.4306` + `Gia_ManAppendObj.4289` | 1,152 | 856 | +296 |
| 319 | `Gia_ManAppendObj.23190` + `Gia_ManAppendObj.23104` + `Gia_ManAppendObj.22238` + `Gia_ManAppendObj.21855` | 1,144 | 852 | +292 |
| 298 | `Gia_ManAppendObj.26602` + `Gia_ManAppendObj.26456` + `Gia_ManAppendObj.26438` + `Gia_ManAppendObj.26200` | 1,212 | 928 | +284 |
| 457 | `Vec_IntPushTwo.26376` + `Vec_IntPushTwo.26099` + `Vec_IntPushTwo.24221` | 600 | 336 | +264 |
| 283 | `Gia_ManAppendObj.27934` + `Gia_ManAppendObj.27787` + `Gia_ManAppendObj.27769` + `Gia_ManAppendObj.27721` | 1,092 | 844 | +248 |
| 292 | `Gia_ManAppendObj.27040` + `Gia_ManAppendObj.26888` + `Gia_ManAppendObj.26825` + `Gia_ManAppendObj.26767` | 1,068 | 820 | +248 |
| 280 | `Gia_ManAppendObj.28165` + `Gia_ManAppendObj.28088` + `Gia_ManAppendObj.28078` + `Gia_ManAppendObj.28065` | 1,100 | 864 | +236 |
| 289 | `Gia_ManAppendObj.27343` + `Gia_ManAppendObj.27330` + `Gia_ManAppendObj.27158` + `Gia_ManAppendObj.27084` | 1,112 | 892 | +220 |
| 122 | `Bac_ObjAlloc.10052` + `Bac_ObjAlloc.9982` + `Bac_ObjAlloc.9977` | 980 | 764 | +216 |
| 466 | `Vec_IntPushTwo.8416` + `Vec_IntPushTwo.8137` + `Vec_IntPushTwo.7884` | 600 | 384 | +216 |
| 340 | `Gia_ManAppendObj.3497` + `Gia_ManAppendObj.3244` + `Gia_ManAppendObj.3204` + `Gia_ManAppendObj.1265` | 1,160 | 948 | +212 |
| 307 | `Gia_ManAppendObj.25772` + `Gia_ManAppendObj.24261` + `Gia_ManAppendObj.24239` + `Gia_ManAppendObj.24145` | 1,208 | 1,004 | +204 |
| 322 | `Gia_ManAppendObj.21800` + `Gia_ManAppendObj.21764` + `Gia_ManAppendObj.21713` + `Gia_ManAppendObj.21683` | 1,208 | 1,008 | +200 |
| 468 | `Vec_IntPushTwo.6777` + `Vec_IntPushTwo.5918` + `Vec_IntPushTwo.3195` | 600 | 400 | +200 |
| 550 | `Vec_WecPush.24326` + `Vec_WecPush.24148` + `Vec_WecPush.22135` | 588 | 388 | +200 |
| 328 | `Gia_ManAppendObj.16179` + `Gia_ManAppendObj.14845` + `Gia_ManAppendObj.14640` + `Gia_ManAppendObj.13225` | 1,208 | 1,016 | +192 |
| 455 | `Vec_IntPushTwo.27798` + `Vec_IntPushTwo.27733` + `Vec_IntPushTwo.27444` | 600 | 408 | +192 |
| 277 | `Gia_ManAppendObj.28330` + `Gia_ManAppendObj.28317` + `Gia_ManAppendObj.28290` + `Gia_ManAppendObj.28268` | 1,208 | 1,032 | +176 |
| 464 | `Vec_IntPushTwo.9346` + `Vec_IntPushTwo.9201` + `Vec_IntPushTwo.8524` | 600 | 424 | +176 |
| 316 | `Gia_ManAppendObj.23754` + `Gia_ManAppendObj.23653` + `Gia_ManAppendObj.23371` + `Gia_ManAppendObj.23363` | 1,208 | 1,040 | +168 |
| 331 | `Gia_ManAppendObj.12357` + `Gia_ManAppendObj.10335` + `Gia_ManAppendObj.9774` + `Gia_ManAppendObj.9720` | 1,208 | 1,044 | +164 |
| 556 | `Vec_WecPush.7883` + `Vec_WecPush.6779` + `Vec_WecPush` | 448 | 284 | +164 |
| 295 | `Gia_ManAppendObj.26700` + `Gia_ManAppendObj.26693` + `Gia_ManAppendObj.26664` + `Gia_ManAppendObj.26623` | 1,208 | 1,052 | +156 |
| 461 | `Vec_IntPushTwo.14636` + `Vec_IntPushTwo.10568` + `Vec_IntPushTwo.10128` | 600 | 444 | +156 |
| 459 | `Vec_IntPushTwo.24201` + `Vec_IntPushTwo.21936` + `Vec_IntPushTwo.16260` | 600 | 452 | +148 |
| 825 | `Vec_IntPush.28393` + `Vec_IntPush.26899` + `Vec_IntPush.21605` | 336 | 188 | +148 |
| 301 | `Gia_ManAppendObj.26021` + `Gia_ManAppendObj.25985` + `Gia_ManAppendObj.25968` + `Gia_ManAppendObj.25940` | 1,208 | 1,072 | +136 |
| 554 | `Vec_WecPush.15415` + `Vec_WecPush.15384` + `Vec_WecPush.14730` | 548 | 436 | +112 |
| 744 | `Vec_IntFillExtra.10338` + `Vec_IntFillExtra.8869` + `Vec_IntFillExtra.8556` | 228 | 120 | +108 |
| 548 | `Vec_WecPush.27732` + `Vec_WecPush.26367` + `Vec_WecPush.24335` | 504 | 408 | +96 |
| 552 | `Vec_WecPush.22013` + `Vec_WecPush.16535` + `Vec_WecPush.16259` | 512 | 420 | +92 |
| 546 | `Vec_WecPush.28583` + `Vec_WecPush.27818` + `Vec_WecPush.27799` | 524 | 444 | +80 |
| 1052 | `Msat_ClauseVecFree` + `Parse_StackOpFree` + `Parse_StackFnFree` | 80 | 16 | +64 |
| 965 | `Intp_ManPrintClause` + `Inta_ManPrintClause` + `Int_ManPrintClause` | 116 | 60 | +56 |
| 1040 | `Msat_QueueFree` + `Vec_WrdFree.14724` + `Vec_IntFree.12464` | 80 | 28 | +52 |
| 162 | `Vec_QuePush.25885` + `Vec_QuePush.13147` + `Vec_QuePush.12774` | 652 | 604 | +48 |
| 1024 | `Mpm_LibLutFree` + `If_LibLutFree` + `Map_NodeVecFree` | 100 | 52 | +48 |
| 350 | `Cba_NtkSetMap2.10753` + `Cba_NtkSetMap.10743` + `Cba_NtkSetMap2` | 280 | 236 | +44 |
| 525 | `Gia_ManAppendCo.25778` + `Gia_ManAppendCo.24238` + `Gia_ManAppendCo.23990` | 544 | 500 | +44 |
| 668 | `Gia_ManAppendCi.28383` + `Gia_ManAppendCi.28327` + `Gia_ManAppendCi.28287` + `Gia_ManAppendCi.28163` | 548 | 504 | +44 |
| 884 | `IoCommandWriteSmv` + `IoCommandWriteGml` + `IoCommandWriteEqn` + `IoCommandWriteDot` | 588 | 544 | +44 |
| 528 | `Gia_ManAppendCo.23370` + `Gia_ManAppendCo.23103` + `Gia_ManAppendCo.21854` + `Gia_ManAppendCo.21802` | 844 | 804 | +40 |
| 671 | `Gia_ManAppendCi.28091` + `Gia_ManAppendCi.27931` + `Gia_ManAppendCi.27767` + `Gia_ManAppendCi.27656` | 588 | 548 | +40 |
| 505 | `cuddCacheLookup` + `cuddCacheLookup2Zdd` + `cuddCacheLookup2` | 108 | 72 | +36 |
| 950 | `Abc_NodeSupport_rec` + `ddSupportStep2` + `ddSupportStep` | 76 | 48 | +28 |
| 701 | `Gia_ManAppendCi.9251` + `Gia_ManAppendCi.7888` + `Gia_ManAppendCi.7818` | 396 | 372 | +24 |
| 1047 | `Vec_IntFree.6470` + `Vec_IntFree.6137` + `Vec_IntFree.5966` | 80 | 56 | +24 |
| 674 | `Gia_ManAppendCi.27473` + `Gia_ManAppendCi.27386` + `Gia_ManAppendCi.27341` + `Gia_ManAppendCi.27327` | 612 | 592 | +20 |
| 698 | `Gia_ManAppendCi.21663` + `Gia_ManAppendCi.14844` + `Gia_ManAppendCi.9718` + `Gia_ManAppendCi.9583` | 608 | 588 | +20 |
| 1033 | `Extra_UnateInfoDissolve` + `Mini_AigStop.27358` + `Vec_IntFree.26545` | 44 | 24 | +20 |
| 1035 | `Vec_IntAlloc.26544` + `Vec_IntAlloc.8567` + `Vec_IntAlloc.8470` | 128 | 108 | +20 |
| 1042 | `Super2_LibStop` + `Vec_IntFree.9607` + `Vec_IntFree.8565` | 44 | 24 | +20 |
| 1044 | `Vec_IntFree.8471` + `Vec_IntFree.8029` + `Vec_StrFree` | 80 | 60 | +20 |
| 987 | `Vec_PtrFreeP.25462` + `Vec_IntFreeP.12465` + `Vec_IntFreeP.12453` | 84 | 68 | +16 |
| 530 | `Gia_ManAppendCo.21716` + `Gia_ManAppendCo.21686` + `Gia_ManAppendCo` | 592 | 580 | +12 |
| 695 | `Gia_ManAppendCi.21761` + `Gia_ManAppendCi.21712` + `Gia_ManAppendCi.21682` | 408 | 396 | +12 |
| 989 | `Vec_PtrFreeP.12452` + `Vec_IntFreeP.11620` + `Vec_PtrFreeP` | 88 | 76 | +12 |
| 703 | `Gia_ManAppendCi.4287` + `Gia_ManAppendCi.449` + `Gia_ManAppendCi` | 412 | 404 | +8 |
| 991 | `Vec_IntFreeP.8021` + `Vec_IntFreeP` + `Vec_WrdFreeP` | 60 | 52 | +8 |
| 1011 | `Bbl_ManFileSize` + `Extra_FileSize` + `Abc_FileSize` | 44 | 36 | +8 |
| 447 | `Mem_FixedEntryFetch` + `Aig_MmFixedEntryFetch` + `Fraig_MemFixedEntryFetch` | 108 | 104 | +4 |
| 677 | `Gia_ManAppendCi.27155` + `Gia_ManAppendCi.27082` + `Gia_ManAppendCi.27038` + `Gia_ManAppendCi.26891` | 620 | 616 | +4 |


## Reproduce

Build the [replay driver](abc-joint-replay.cpp) and generate the group manifest from the archived pair records. The `full` mode accepts an array of scoped output rows, so it has the winning pair sequence to replay.

```sh
llvm=/usr/lib/llvm-23/bin
"$llvm/clang++" $("$llvm/llvm-config" --cxxflags) -std=c++20 -O2 \
  experiments/lto/abc-joint-replay.cpp -o /tmp/abc-joint-replay \
  $("$llvm/llvm-config" --ldflags --libs --system-libs)
python3 experiments/lto/abc-joint-groups.py \
  experiments/lto/spec2026-abc-gap-results.jsonl > /tmp/abc-joint-groups.json
/tmp/abc-joint-replay stock.0.4.opt.bc /tmp/abc-joint-groups.json scoped
```

[Machine-readable results and pairwise orders](spec2026-abc-joint-results.jsonl)
