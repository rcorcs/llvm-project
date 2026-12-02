# Where MergeReg trails HyFM+HyBF on ABC

ABC's linked `.text` under AArch64 Full LTO was 5,898,332 bytes with stock LLVM, 5,807,524 bytes with archived HyFM+HyBF, and 5,825,764 bytes with standalone MergeReg. The remaining gap is **18,240 bytes**. The audit reused the comparator logs and replayed MergeReg on optimized bitcode from a stock LLVM 23.1.6 relink. The relink reproduced the stock linked text size. [Standalone run and build settings](SPEC2026-STANDALONE.md#abc-follow-up-with-per-candidate-attempts)

## Whole functions

HyFM logged 1,054 accepted pairs. Of those, 270 consumed a helper created by an earlier HyFM merge. MergeReg accepted 10 whole-function pairs with a previously merged body. HyFM's helpers are absent from stock IR, which leaves 784 archived pairs with two original functions for exact replay. The standalone MergeReg run accepted 109 of those exact pairs in its whole-function phase.

| Exclusive outcome for pairs of original functions | Pairs |
| --- | ---: |
| Accepted as the exact whole-function pair in the standalone run | 109 |
| Blocked by MergeReg's legality checks on stock IR | 299 |
| Initially ranked, local replay rewrote the pair and reduced text | 133 |
| Initially ranked, local replay rewrote the pair but text grew or tied | 233 |
| Initially ranked, local screening scope unavailable, complete-module replay grew text | 2 |
| Absent from the initial shortlist, local replay reduced text | 3 |
| Absent from the initial shortlist, local replay grew or tied | 5 |
| **Total** | **784** |

MergeReg's first legality failure was a function attribute or ABI restriction for 222 pairs and an unsupported call for 77. Looking at both functions, `inlinehint` appeared in 183 blocked pairs. Unsupported integer min/max intrinsics also recur, including `llvm.smax.i32` in 40 pairs, `llvm.smin.i32` in 12, and `llvm.umax.i32` in 10. These counts can overlap.

All 376 eligible unaccepted pairs rewrote under at least one of MergeReg's lowerings. Of these, 238 grew or tied in scoped replay. The two pairs without usable scopes rewrote in complete-module replay and grew text by 4 and 48 bytes with their smaller lowering. `Abc_ManResubDivsD.5251` with `Abc_ManResubDivsD` grew text by 1,196 bytes in complete-module replay using its smaller lowering, even though HyFM estimated a saving of 950 TTI cost units. A second pair, `oSplitByDep` + `iSplitByDep`, grew complete-module text by 1,228 bytes using its smaller lowering. HyFM's log calls these values `BinSizes`. The implementation estimates IR cost with TTI and includes a thunk charge. The values provide no native byte measurement for individual HyFM merges.

### Shortlist coverage and attempt order

The initial fingerprint shortlist omitted just eight legal archived pairs. Three reduced complete-module native object text in isolated replay.

| Initially omitted pair | Complete-module bytes saved |
| --- | ---: |
| `Abc_NodeIfToHop2_rec` + `Llb_ManGroupCreate_rec` | 132 |
| `Gia_PolynCoreDupTreePlus_rec` + `Gia_ManMiter_rec` | 108 |
| `Gli_ManCreateCi` + `Rwt_ManAddVar` | 24 |

Each of these three pairs shares at least one endpoint with another whole-function merge in the standalone run. Their isolated savings cannot be treated as additional savings on top of that run.

The first whole-function batch can be reconstructed exactly from the initial ordered shortlist, the two-attempt rule, and the recorded 256 committed pairs. Replaying the selection rules reconstructs all 2,204 screen trials and the commit order. The initial shortlist contained 477 archived pairs, of which 202 fell after the first batch's stopping point. For the other 275, the outcomes were:

| First-batch decision | Archived pairs | Saved text in an isolated scoped replay, among skipped or rejected pairs |
| --- | ---: | ---: |
| Accepted | 78 | |
| Rejected by the local screen | 95 | 0 |
| Skipped after an endpoint reached two attempts | 62 | 17 |
| Skipped because an endpoint was reserved by an earlier selection | 40 | 27 |

Two ranked pairs that hit the first-batch attempt limit, `CmdCommandMvsis` + `CmdCommandSis` and `Cba_BlastMultiplier` + `Wlc_BlastMultiplier`, saved **556** and **456** bytes respectively in complete-module native object replay. Neither pair shared an endpoint with an accepted whole-function merge anywhere in the standalone run. A pair skipped for a reservation, `Vec_MemHashInsert.27549` + `Vec_MemHashInsert.27147`, saved 428 bytes in the complete module. The standalone run used both of those endpoints in other whole-function pairs. The log does not record these pairs' individual decisions in later batches. Across all 133 initially ranked scoped winners, 89 had neither endpoint accepted in another whole-function merge.

## Conditional branch regions

HyBF logged 1,420 fusions across 851 parents. Its archived messages identify the parent function and fusion kind. They contain no branch or block selectors. MergeReg's branch proposal and acceptance counts can therefore be compared at parent level.

| HyBF parents | Parents | HyBF fusions in those parents |
| --- | ---: | ---: |
| HyFM-created helpers | 226 | 393 |
| Stock definitions with at least one initial MergeReg branch proposal | 552 | 917 |
| Stock definitions with zero initial MergeReg branch proposals | 73 | 110 |
| **Total** | **851** | **1,420** |

Across the archived parent names, 98 had an accepted MergeReg branch pair and 262 had an accepted same-parent branch or general-region pair. Those groups account for 222 and 523 of HyBF's reported fusions, respectively. A shared parent name cannot identify the same fusion. Also, HyBF ran after HyFM, so a matching name need not have the same body in the stock snapshot.

`Gia_ObjSetGateLevel`, `Gia_ObjSetGateLevel.28667`, and `Sbl_ManTestSat` had zero initial MergeReg branch proposals and six logged HyBF fusions between them. `Abc_FlowRetime_ConstrainConserv` had 82 initial MergeReg branch proposals and no accepted same-parent merge in the standalone run. It had two logged HyBF fusions. To assign individual HyBF events to search, lowering, or size, the reference needs block identities or before-and-after IR.

## What the evidence isolates

For the archived original-function pairs that can be reproduced on stock IR, the largest observed gaps are legality and generated size. Only eight legal pairs were absent from the first shortlist, while the attempt limit and conflicts also kept some already-ranked, profitable pairs from being screened in the first batch. The largest single legality restriction identified was `inlinehint`. The pairs `CmdCommandMvsis` + `CmdCommandSis` and `Cba_BlastMultiplier` + `Wlc_BlastMultiplier` are concrete cases for testing changes to attempt order.

The 18,240 linked bytes cannot be allocated to these categories from the archive. The individual replays start from one stock snapshot, candidate pairs overlap, and the reference logs do not record native bytes per transformation. The complete-module native object baseline was 5,893,348 text bytes, before final linking. Complete-module replay tested 12 lowerings of 10 pairs. Replay validates LLVM IR and measures native object text.

## Audit artifacts

The [audit records](spec2026-abc-gap-results.jsonl) contain all 1,054 HyFM pair records and all 851 HyBF parent records, including archived TTI estimates, the first-batch reconstruction, and measured MergeReg replays where available. The [replay driver](abc-gap-audit.cpp) uses MergeReg's actual ranking, legality checks, lowerings, scoped cloning, wrapper cleanup, and native text measurement. It takes the pre-codegen optimized stock LTO bitcode and a JSON array of selectors. Pair records take `id`, `left`, `right`, and optional `fuse_cfg`. Branch inventory takes `parent`. Scoped replay tries the default CFG-fusing lowering first and tries the conservative lowering if the first does not reduce text. Complete-module mode runs the selected lowering on an independent copy of the stock module.


Build the audit driver from the MergeReg checkout on the LLVM 23 host. To reproduce the input snapshot, relink the stock ABC Full LTO objects with LLD's `--save-temps` and use the resulting `*.0.4.opt.bc`. The JSONL audit contains the original symbol names and both selector orders for ranked HyFM pairs. Use the ranked order for their replay.

```sh
llvm=/usr/lib/llvm-23/bin
"$llvm/clang++" $("$llvm/llvm-config" --cxxflags) -std=c++20 -O2 \
  experiments/lto/abc-gap-audit.cpp -o /tmp/abc-gap-audit \
  $("$llvm/llvm-config" --ldflags --libs --system-libs)

/tmp/abc-gap-audit stock.0.4.opt.bc archived-hyfm-pairs.json inventory
/tmp/abc-gap-audit stock.0.4.opt.bc replay-pairs.json local
/tmp/abc-gap-audit stock.0.4.opt.bc replay-pairs.json full
/tmp/abc-gap-audit stock.0.4.opt.bc archived-hybf-parents.json branches
```
