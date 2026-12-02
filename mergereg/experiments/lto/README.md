# MergeReg with Full LTO on SPEC CPU 2026

MergeReg runs at the end of LLVM's default Full LTO optimization pipeline, before the linker emits machine code. At that point it can pair regions from different input translation units in the combined IR module. The Linux ELF plugin uses the standalone rewrite engine with a three-phase search.

## Build and test

Use a matching LLVM 23 installation with shared libLLVM, Clang, lld, and the LLVM utilities. The configuration below was tested on AArch64 Linux with LLVM 23.1.6.

```sh
llvm_bin=/usr/lib/llvm-23/bin
cmake -G Ninja -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_DIR="$("$llvm_bin/llvm-config" --cmakedir)"
cmake --build build
ctest --test-dir build --output-on-failure
```

The build produces `build/MergeRegLTO.so`. The Full LTO tests check rank-only equivalence, branch arms longer than 32 blocks, cross-file merges in one screened batch, shared-body reuse with one attempt per candidate, linked text savings, and matching program outputs. The plugin's Full LTO hook stays inactive during ThinLTO.

The historical comparator is an explicit `HybridMergingLTO` build target. The normal build and MergeReg regression tests use MergeReg alone.

## Use in a link

Pass `-flto=full` when compiling the input files and at the final Clang link. Load the pass plugin in lld.

```sh
llvm_bin=/usr/lib/llvm-23/bin
"$llvm_bin/clang" -Os -flto=full -c a.c -o a.o
"$llvm_bin/clang" -Os -flto=full -c b.c -o b.o
"$llvm_bin/clang" -Os -flto=full --ld-path="$llvm_bin/ld.lld" \
  -Wl,--lto-O2 -Wl,--load-pass-plugin="$PWD/build/MergeRegLTO.so" \
  a.o b.o -o app
```

The plugin searches the module in this order.

1. **Whole functions.** Visit eligible functions by descending squared opcode histogram magnitude and compare each query with compatible functions later in that order by Manhattan distance. Rerank after each accepted batch so newly shared bodies can pair with other functions.
2. **Branches.** Compare opposite sides of each conditional, including the successor blocks and complete dominated arms. Process nested conditional branches as their own search roots.
3. **Any region.** Use cost-aware shingle retrieval for blocks, complete loops, straight-line CFG windows, and mixed whole-function/partial-region pairs. Windows use geometrically spaced prefixes and the full chain. The index still uses per-query posting probes to propose partners.

Both endpoints spend one attempt when a pair enters screening. Rechecking a subset of a rejected batch also costs one attempt per endpoint. A failed pair stays tried for those candidate versions. An outlined shared body starts with fresh attempts. Rewrites invalidate candidates in changed parent functions because cleanup can change block identities, instructions, and boundaries. Candidates in unchanged parents retain their history. Each phase runs until it yields no more eligible pairs.

MergeReg prices the affected functions with target-specific TTI `TCK_CodeSize` instruction costs. A trial clones the participating definitions and the direct callers that wrapper inlining may rewrite. It materializes referenced declarations when needed. MergeReg sums costs before and after rewriting the trial IR, including new helpers and any callers it changed. It commits batches that reduce the estimated cost and discards the scratch IR on rejection. An immediate singleton can reuse its screen result. Larger batches check the union of affected definitions, and rejected batches can be split and retried.

For whole-function pairs, the pass also tries inlining the small local wrappers into direct callers. It retains the shared body and removes a wrapper once all its uses are gone. The measured object includes the changes to the callers. The screen first tries lowering that shares complete blocks, compatible successors, and returns and removes an unused selector argument. It retries with separate entries and the original short-run charge if the first lowering fails the screen. Full LTO omits lifetime markers in the shared body when selecting between original allocas could invalidate their operands.

| Environment variable | Default | Effect |
| --- | --- | --- |
| `MERGEREG_LTO_MODE` | `apply` | `rank` records search work. `apply` also evaluates and commits profitable batches. |
| `MERGEREG_LTO_START_PHASE` | `whole-functions` | Starts at the named phase and runs the remaining phases in order. |
| `MERGEREG_LTO_END_PHASE` | `any-region` | Stops after the named phase. |
| `MERGEREG_LTO_SEARCH` | `current` | `reference` uses reference whole-function and branch search. `hyfm` uses the reference whole-function search and skips the dedicated branch phase. Both use MergeReg's general-region search if that phase is enabled. |
| `MERGEREG_LTO_ATTEMPTS_PER_CANDIDATE` | 2 | Caps partner screens and split-batch retries for each live candidate version. |
| `MERGEREG_LTO_BATCH_SIZE` | 32 | Caps the number of pairs grouped in one TTI profitability trial. |
| `MERGEREG_LTO_ALIGN_COMPLETE_BLOCKS` | 0 | Set to 1 to try positional alignment of complete payload blocks for whole-function pairs. The rewrite shares compatible branch edges and pairs same-type PHIs in corresponding blocks. |
| `MERGEREG_LTO_REGION_MARGIN_PERCENT` | 40 | Requires this many extra TTI cost units per 100 selected IR instructions for ordinary region trials, with a minimum margin of four units. Single-entry in-place fusions that introduce no new calls, selects, or stack slots use a one-unit margin. |
| `MERGEREG_LTO_PHI_MARGIN_EDGE_THRESHOLD` | 0 | Sets the net increase in PHI incoming edges at which an in-place fusion uses the ordinary region margin. Zero disables this check. |
| `MERGEREG_LTO_PHI_EDGE_COST` | 3 | Charges for added PHI incoming edges on region and CFG-expanding whole-function rewrites. |
| `MERGEREG_LTO_SELECT_COST` | 0 | Adds a surcharge beyond the target's instruction estimate for net new selects. |
| `MERGEREG_LTO_THUNK_COST` | 10 | Sets the base cost floor for calls into MergeReg helpers. |
| `MERGEREG_LTO_ARGUMENT_COST` | 5 | Adds to the helper-call floor for each argument. |

The four cost weights are measured in fifths of one TTI cost unit. An ABI-identical tail forwarding wrapper keeps its one-unit floor independently of these settings. Linker summaries record the effective values in `tti_weights`.

The linker reports a JSON line prefixed with `mergereg-lto:`. It records per-phase candidate counts, `cost_trials`, accepted selectors, failures, `screen_ms`, and total pass time. `tti_cost_saved` sums the estimated cost reductions of accepted scopes. TTI costs are estimates and use target cost units. The runner measures final linked `.text` after normal code generation. The LTO profitability gate performs zero full-module clones and zero native object emissions. Set `MERGEREG_LTO_PROGRESS=1` to log phase and accepted-batch progress during a link.

HyFM sums TTI costs, charges a fractional PHI cost and estimates retained thunks at `2 + merged argument count`. MergeReg uses that thunk estimate for retained wrappers and prices an ABI-identical tail forwarding wrapper as one unit. Compact whole-function merges use the fractional PHI charge. Whole-function merges that expand the CFG or add stack slots and all region merges use additional charges for new CFG blocks, PHI incoming edges, stack slots and shared helper frames. Removing a PHI incoming edge or block earns zero credit from those reserves. In Graph500, a region trial removed 63 PHI incoming edges from the affected scope while growing linked `.text` by 92 bytes. Trial scopes also copy the COMDAT groups of participating C++ definitions.

The untuned TTI gate grew FLAC by 86,732 linked text bytes in the Reference + general profile. The tuned gate saved 1,276 bytes on FLAC, 2,168 on Zstandard and 464 on ASTC. LBM and Graph500 matched stock. All five binaries passed their SPEC test workloads. FLAC built in 26.096 s with the tuned gate versus 213.101 s with untuned TTI. These measurements use LLVM 23.1.6 on AArch64 Linux. The native gate remains the historical comparator for the size and build-time plots.

The subsequent shape-specific cost model with the 40% margin saved 40 bytes on Neutron, 1,520 on FLAC, 2,160 on Zstandard, and 416 on ASTC in the Reference + general profile. NAB matched stock. The looser whole-function estimate saved more on some cases and regressed NAB by 932 bytes. The intermediate model that charged CFG expansion with a 20% region margin reduced that regression to 64 bytes. LBM, Graph500, NTest, and TeaLeaf stayed at stock size in the intermediate checks.

The geometric-mean comparison gives each program equal weight and reports `1 − geomean(variant .text / stock .text)`. Across the 17 programs in the archived native-gate comparison, HyFM+HyBF saved 1.370% and the best MergeReg profile saved 0.783%. Directly sharing equivalent private functions now saves 940 bytes on Neutron, ahead of HyFM+HyBF's 740 bytes. This lowering retains the original CFG and uses forwarding wrappers, so the TTI gate can price the body without charging for a new selector and PHI traffic.

On NAMD, HyFM alone saved 10,772 of HyFM+HyBF's 11,540 bytes. Supporting unconstrained `llvm.fmuladd` and `llvm.fma` made the five large `ComputeNonbondedUtil` pairs legal in MergeReg. In offline replays, each of the five rewrites grew AArch64 object `.text` with both lowerings, even though raw TTI predicted savings. The smaller of the two regressions for each pair still grew `.text` by 2,004 to 3,800 bytes. An offline trial of ordered block pairing also grew all five objects. The gate rejects the bad rewrites. Recovering the NAMD wins requires a lowering that shares more of the original control and data flow, with linked size measured independently.

### Expanded SPEC cohort and cost-weight replays

The expanded plots use the same stock Full LTO baseline per program and add a program when all five configurations pass the SPEC test workload. The build-time comparison uses observed wall-clock times. Builds can overlap across queues, and some stock and HyFM+HyBF controls are reused. The original two-panel plots are limited to programs with archived native-gate results.

The cost-weight replays use Reference + general and the same stock and default-profile sizes as the main cohort. The first sweep kept the 40% region margin. Lowering the PHI-edge charge from 0.6 to 0.4 TTI units and adding a 0.4-unit select surcharge gained 332 bytes on FLAC and 56 bytes on NAB, and lost 24 bytes on Zstandard. Six other programs stayed at their default sizes. The setting raised geometric-mean savings by 0.031 percentage points on those nine programs. On FLAC, the PHI change alone recovered the entire 332 bytes and enabled four additional general-region merges. The select change alone left FLAC unchanged and cost 28 bytes on Zstandard. With a lighter PHI charge and cheaper helper calls, FLAC and Zstandard saved another 176 and 88 bytes respectively over the default, while NAB grew by 8 bytes. The measured weights and per-link summaries are in `tti-geomean/spec2026-tti-cost-weight-results.jsonl`.

CloverLeaf's sole accepted region merge grew linked `.text` by 1,940 bytes. The merge qualified for the one-unit fast path despite a large increase in PHI incoming edges. Raising the ordinary margin from 40% to 80% left its 156.2-unit estimated saving unchanged. Increasing the PHI-edge charge to one unit lowered the estimated saving to 25 units, so the merge still passed. Requiring the ordinary margin for any PHI growth prevented the regression and cost 504 bytes on FLAC. Using a threshold of 64 additional edges also prevented the regression and retained the default sizes in the follow-up checks. The threshold selects the profitability margin for an otherwise eligible merge.

The 18-program snapshot includes Cactus. HyFM+HyBF saves 27,004 bytes there, and the best MergeReg variant saves 19,288. The Reference + general build took 38.9× stock wall-clock time and logged 1,077 seconds in candidate screening. The VPR stock and Reference builds validated. The VPR HyFM+HyBF link crashed in HyBF's `RegionReplicator::replicateCFG`, so VPR is outside the matched comparison.

For the first NAMD pair, MergeReg's CFG-sharing lowering increased PHI incoming edges from 902 to 6,828 across the two functions and their shared body. The AArch64 functions went from 430 to 1,481 stack-relative load and store instructions. HyFM's shared body had 1,151 PHI incoming edges and 475 stack-relative loads and stores. Correlated propagation, jump threading, and GVN-based cleanup pipelines all left over 3 KB of object growth in the MergeReg case.

### NAMD, Cactus, and Zstandard follow-up

One MergeReg configuration beat the archived HyFM+HyBF results for all three programs with LLVM 23.1.6 on AArch64 Linux. Use Reference + general, complete-block alignment, and a 60% region margin. All three runs validated against the SPEC test inputs with the TTI gate. Values are linked `.text` bytes.

| Program | Stock | HyFM+HyBF | MergeReg | Extra bytes saved |
| --- | ---: | ---: | ---: | ---: |
| NAMD | 82,200 | 70,660 | 68,152 | 2,508 |
| Cactus | 1,174,020 | 1,147,016 | 1,144,368 | 2,648 |
| Zstandard | 201,932 | 198,104 | 197,500 | 604 |

- **NAMD.** Matching full payload blocks preserves more of the original CFG than matching profitable fragments. Assigning each matched value one temporary SSA slot and transferring corresponding PHIs along shared incoming edges saves 4,212, 3,452, 1,516, 3,560, and 1,096 object bytes on the five isolated pairs. For the first pair, the previous rewrite produced 6,828 PHI incoming edges, HyFM produced 1,151, and the new rewrite produces 657. The linked run commits all five, two other whole-function pairs, and six regions. Keeping separate PHI slots saved 8,440 linked bytes. Pairing the PHI state raised that to 14,048.
- **Cactus.** HyFM accounts for the overall improvement even though its branch-fusion follow-up can change individual functions. The four largest missed whole-function pairs in the HyFM log were blocked by alias scope declarations. The LTO emitter omits those declarations along with their scoped alias metadata. The Reference profile with the original block alignment and 40% margin accepted three of those four pairs, 35 whole-function pairs in all, and 10 branch pairs. It produced 1,134,472 bytes in 64 seconds. The common configuration produced 1,144,368 bytes in 1,128 seconds, or 37.6× the recorded stock build time.
- **Zstandard.** HyBF alone saves 3,072 linked bytes and HyFM alone saves 1,088. The bit-count and funnel-shift intrinsics made more whole functions eligible. The alignment keeps immediate operands constant. Region candidates in functions with memory parameter contracts can now participate while keeping those contracts on the parent boundary. With the original block alignment, the changes saved 3,816 bytes at a 40% margin, 3,956 at 60%, and 3,764 at 80%. Complete-block alignment raised savings at 60% to 4,432 bytes.

Per-link results are in `tti-geomean/spec2026-three-targets-results.jsonl`.

### Whole-suite run

The full-suite queue comes from the installed `CPU.bset` and includes both rate and speed entries. Each entry gets six builds under the same LLVM 23.1.6 AArch64 Full LTO settings, followed by SPEC test-input validation. The runner builds one configuration at a time with two frontend jobs. All MergeReg profiles share the 60% TTI region margin and default cost weights. Complete-block alignment applies to whole-function pairs. The two `specrand` entries are tracked separately from the geomean.

| Configuration | Active search phases |
| --- | --- |
| Stock | Stock Full LTO |
| Reference | Reference whole-function and branch search |
| Reference + general | Reference whole-function and branch search, then general region search |
| HyFM search + general | Reference whole-function search, then general region search |
| General alone | General region search |
| HyFM+HyBF | Ported HyFM and HyBF passes |

The figures and raw results are refreshed in `full-suite/` as builds complete. Each plotted configuration uses its validated stock counterpart, so an unavailable result leaves the other comparisons visible. The geomean uses entries with all five comparisons. The build-time figure uses observed wall-clock ratios on a logarithmic scale. To regenerate the figures from a saved snapshot, run:

```sh
python3 experiments/lto/plot-spec2026-full-suite.py \
  experiments/lto/full-suite/results.jsonl experiments/lto/full-suite/queue.txt \
  experiments/lto/full-suite
```

## Run SPEC

Use an installed SPEC CPU 2026 tree and a new output directory. The runner creates external configs and separate SPEC `output_root` directories for stock Full LTO, rank-only, and apply. It records build wall time separately from workload validation and measures the final ELF executable's `.text` sections with `llvm-size`. The corresponding SPEC logs and reports remain under each profile directory.

```sh
python3 experiments/lto/run-spec2026.py \
  --spec-root /path/to/installed/spec2026 \
  --llvm-bin /usr/lib/llvm-23/bin \
  --plugin build/MergeRegLTO.so \
  --work /path/to/new/mergereg-lto-results \
  --size test
```

The starter set includes ABC, ASTC, Zstandard, LBM, and FLAC. Pass benchmark IDs to select a subset. Use `--size train` or `--size ref` for longer runs and `--build-only` for a build-and-size experiment. Repeat `--profile` to choose individual profiles. The runner exposes `--attempts-per-candidate` and `--batch-size`. It supports a SPEC-compatible Fortran compiler wrapper via `--fc` for other benchmarks.

Each benchmark/profile produces one record in `results.jsonl` containing the linked text size, build wall time, validation status, and plugin counters. Workload wall time includes the SPEC harness. Use the accompanying vendor result files for timed benchmark runs.

The [standalone MergeReg comparison](SPEC2026-STANDALONE.md) gives the linked text sizes and accepted merge counts for all three search phases.

## Compare current and reference search on ABC

Configure the LTO plugin with `-DMERGEREG_ENABLE_REFERENCE_SEARCH=ON`. Use `--profile mergereg --end-phase branches` in both arms, with `--search current` or `--search reference`. This loads the MergeReg pass for both links. Reference mode borrows candidate discovery from the in-tree HyFM and HyBF ports. Both arms use MergeReg's lowerer and TTI profitability checks.

HyFM's queue tries one partner per anchor and immediately reinserts an accepted helper. Reference mode reuses a profitable singleton estimate so the whole-function queue sees acceptance immediately. The current whole-function agenda uses the configured batch size. Branches use the same batch policy in both arms. The reference branch agenda enumerates CFM and SEME proposals in post-order, with CFM proposals first for each root. MergeReg's trial policy resolves profitability and conflicts. CFM proposals requiring region replication are counted separately because replication is part of the comparator rewrite. These differences matter when interpreting the results against the archived HyFM-plus-HyBF executable.

## Historical reference results

The [SPEC CPU 2026 comparison](SPEC2026-HYBRID-COMPARISON.md) reports linked text reductions and validation across seven benchmarks.

HyFM uses pairwise block alignment with its multi-tier profitability checks and the artifact's default fingerprint search and one trial per selected function. HyBF evaluates both CFM-CS and SEME-Fusion and uses pairwise block alignment for SEME-Fusion. The port takes both implementations and their shared merger from the CC 2023 artifact. [Artifact commit](https://github.com/rcorcs/llvm-project/tree/f13ddc84c53eed2bc52f0be0dbf73566bf62c70e)

The port checks opaque-pointer call signatures and intrinsic immediate operands explicitly. It intersects IR flags on shared instructions and rejects a generated PHI when it cannot map a required incoming value. The plugin verifies the module after each pass. The runner also validates the final binaries with SPEC. Use `--keep-going` to save a failed build or validation in `results.jsonl` and proceed with the remaining profiles. The runner returns a failure status if any case failed.

The [earlier three-phase study](SPEC2026-THREE-PHASE-SEARCH.md) preserves results from the previous driver and its additive experiment. The current benchmark runner has standalone MergeReg profiles.

## Single-merge prototype results on AArch64 Linux

All five starter benchmarks passed the SPEC `test` workload in all three profiles. The rank-only executables were byte-for-byte identical to the stock Full LTO executables. The pass times below are from individual builds. [Raw results](spec2026-test-results.jsonl)

| Benchmark | Stock linked text (bytes) | Apply linked text (bytes) | Text saved (bytes) | Rank pass (s) | Apply pass (s) |
| --- | ---: | ---: | ---: | ---: | ---: |
| ABC | 5,898,332 | 5,898,268 | 64 | 7.234 | 90.667 |
| ASTC | 174,492 | 174,492 | 0 | 0.760 | 4.809 |
| Zstandard | 201,932 | 201,928 | 4 | 1.813 | 4.356 |
| LBM | 6,668 | 6,652 | 16 | 0.011 | 0.089 |
| FLAC | 177,664 | 177,664 | 0 | 1.960 | 5.139 |

ABC used the smaller search profile on 290,095 blocks. Its apply pass emitted the baseline and one candidate object before accepting a merge within `Abc_SclReadSurface`. ABC's total executable file shrank by 64 bytes. Zstandard and LBM saved linked text while their total executable files grew by 64 and 48 bytes, respectively. The cross-file regression test saved 44 bytes of linked text.
