# Region Candidate Ranking on SPEC CPU 2026

The shingle index and MinHash/LSH returned the same **6 of 16 known profitable pairs** at the default budget. Both returned **7 of 16** at the expanded budget. The region enumerator produced the exact boundaries of all 16 wins, and both indexes retrieved every winning pair within the lookup cap. Misses came from the per-region neighbor limit, the module's alignment budget, and the final output limit.

## Setup

LLVM 23.1.6 on AArch64 Linux ran the ranker over 22 archived bitcode inputs from the two manual SPEC studies. The replay manifest contains all 83 recorded selections from the normal LCS sweep with shared loop latches enabled. Of these, 58 had a measured object-size result and 16 were smaller. The ranker received the manifest as an observer. Its candidates were ranked against the rest of each module. The study reran the usual size gate for every returned known win using the selectors and orientation emitted by the ranker. [Reference sweep](TTI-COST-STATS.jsonl)

Both methods enumerate blocks, bounded forward and backward CFG windows, branch and switch arms, natural loops and their setup variants, and whole functions. They compare the same typed bigrams within basic blocks. The shingle index stores direct postings. The MinHash index uses 64 components in 32 two-row bands. Both use the same local CFG groups, shape-partitioned postings, coverage and overlap score, and existing block pairing and alignment. Round-robin selection among pair types keeps whole functions, mixed selections, and partial regions in contention for alignment and output. The final score combines shared instructions, operand choices, run counts, boundary edges, and prospective shared latches. Those counts come from the original IR, before extraction or rewriting. [F3M](https://rcor.me/papers/cgo22f3m.pdf) · [Search design](REGION-SEARCH-DESIGN.md)

| Limit | Default | Expanded |
| --- | ---: | ---: |
| Blocks per partial region | 8 | 8 |
| IDs visited per posting | 64 | 96 |
| Posting IDs visited per query | 128 | 256 |
| Neighbors shortlisted per query | 8 | 16 |
| Distinct pairs aligned per module | 128 | 512 |
| Pairs returned per module | 32 | 128 |

## Known wins and first stopping point

A number preceded by `#` is the rank within that module. Every ranked win below was replayed through the existing verifier and AArch64 object-size gate and reproduced its reference saving. *Neighbors* means lookup succeeded and neither side admitted the pair to its short list. *Alignment* means at least one side shortlisted it and the module-wide alignment cap excluded it. *Output (#n)* means the pair was aligned and its final rank exceeded the output cap.

| Case | Object bytes saved | Default shingle | Default MinHash | Expanded shingle | Expanded MinHash |
| --- | ---: | --- | --- | --- | --- |
| F1 (flac_fixed) | 8 | Neighbors | Neighbors | Alignment | Alignment |
| F5 (flac_fixed) | 16 | Neighbors | Alignment | Neighbors | Alignment |
| F6 (flac_fixed) | 4 | Neighbors | Alignment | Alignment | Alignment |
| W3 (zstd_decompress) | 68 | #14 | #13 | #15 | #15 |
| A3 (abc_dfs) | 8 | Neighbors | Neighbors | Alignment | Alignment |
| A4 (abc_dfs) | 8 | Alignment | Alignment | Alignment | Alignment |
| A6 (abc_dfs) | 8 | Alignment | Alignment | Alignment | Alignment |
| W6 (abc_dfs) | 44 | Neighbors | Neighbors | Alignment | Alignment |
| W8 (abc_dfs) | 4 | Neighbors | Neighbors | Neighbors | Neighbors |
| T5 (astc_weights) | 28 | #17 | #17 | #17 | #17 |
| T8 (astc_weights) | 88 | #2 | #2 | #2 | #2 |
| T9 (astc_weights) | 16 | Output (#67) | Output (#67) | #68 | #68 |
| P5 (cpy_long) | 20 | Alignment | Alignment | Output (#345) | Output (#354) |
| L3 (lbm) | 112 | #4 | #4 | #4 | #4 |
| N2 (nab_prm) | 60 | #4 | #4 | #4 | #4 |
| N3 (nab_prm) | 60 | #10 | #10 | #10 | #10 |

The default shortlist is identical for the known wins, although 108 of the 672 returned pairs per index differ. At the expanded budget, both indexes add ASTC T9. The change from rank 67 to rank 68 reflects the wider alignment shortlist. CPython P5 reached alignment only at the expanded budget and ranked #345 with shingles and #354 with MinHash. The FLAC and ABC cases need better prioritization. They already have usable boundaries and lookup evidence.

## Search work and other outcomes

| Budget and index | Posting IDs visited | Pairs aligned | Pairs returned | Summed ranker wall time |
| --- | ---: | ---: | ---: | ---: |
| Default shingle | 22,987,421 | 2,688 | 672 | 4.08 s |
| Default MinHash | 22,990,596 | 2,688 | 672 | 4.39 s |
| Expanded shingle | 45,217,195 | 10,752 | 2,688 | 6.57 s |
| Expanded MinHash | 45,092,635 | 10,752 | 2,688 | 5.88 s |

Wall time is the sum of a single sweep's ranker processes, including input parsing and excluding candidate replays. The two methods reached almost identical lookup and alignment work under equal caps. The small timing differences across runs are exploratory. Across all 83 watched cases, both indexes returned 12 selections at the default budget and 23 at the expanded budget. Four selections missed boundary enumeration in both runs (FLAC B5–B7 and XZ X7), and two eligible pairs per index had no shared lookup key or local group. All of those misses were outside the known winning set. [Per-module counters and watched-pair records](REGION-RANK-STATS.jsonl)

The next ranking change worth testing is a limit on near-duplicate boundary variants from the same parent or seed family before spending the alignment budget. The measurement target is recovering more known and held-out wins at the same number of alignments. The replay set was selected manually and also guided the diversity policy. The study measures recovery of known pairs. Estimating precision and aggregate savings requires measuring other finalists and resolving conflicts among overlapping candidates.

## Smaller candidate budget

The opt-in cost-aware profile changes the module alignment shortlist and final ordering. Retrieval and the per-region neighbor list use the existing score. The new scores limit the influence of large raw match counts and consider coverage, boundary edges, values defined in the region and used outside it, operand choices, and compatible loop latches. The scores are heuristics on the unmodified IR.

With the existing expanded lookup settings (96 posting IDs, 256 visits and 16 neighbors per query), the profile retained all seven expanded-budget wins with a cap of 256 alignments and 32 returned pairs per module. Both indexes found the same winners. All seven reproduced their original AArch64 text savings.

| Scoring | Alignments per module | Results per module | Alignments per index across the corpus | Results per index across the corpus | Known wins per index |
| --- | ---: | ---: | ---: | ---: | ---: |
| Existing | 512 | 128 | 10,752 | 2,688 | 7 |
| Existing | 512 | 32 | 10,752 | 672 | 6 |
| Cost-aware | 512 | 32 | 10,752 | 672 | 7 |
| Cost-aware | 256 | 32 | 5,376 | 672 | 7 |
| Existing | 1,024 | 128 | 21,504 | 2,688 | 8 |

ASTC T9 moved from rank 68 to 27 under the 256-alignment profile. Other cases moved down within the top 32, including ASTC T8 from rank 2 to 30. At an output cap of 16, this cost-aware profile would recover four of the seven known wins. The existing 512-alignment score would recover five. The existing 1,024-alignment configuration adds FLAC F1 at rank 13.

Across the 22 modules, the single shingle sweep took 6.47 s for the existing expanded profile and 8.08 s for the 256-alignment cost-aware profile. A separate timing run rotated three profiles across SQLite, ABC DFS, ASTC weights, and FLAC fixed. Median ranker wall times across three repetitions were 3.84 s for the existing profile, 3.93 s for cost-aware scoring at 512 alignments, and 3.98 s at 256. The output cap reduces the number of pairs available for expensive speculative rewrites and object-size checks. These sweeps timed ranking and remeasured the watched wins. End-to-end compile time with an automatic code-generation budget remains to be established.

```sh
python3 experiments/rank-sweep.py build/mergereg /path/to/first /path/to/followup \
  --posting-cap=96 --probe-budget=256 --neighbors=16 \
  --cost-aware --align-budget=256 --limit=32
```

## Reproduce

From the MergeReg directory, pass the paths of the archived bitcode directories and a binary built with LLVM 23.1.6 or a compatible LLVM 23 release.

```sh
python3 experiments/rank-sweep.py build/mergereg /path/to/first /path/to/followup > default.jsonl
python3 experiments/rank-sweep.py build/mergereg /path/to/first /path/to/followup \
  --posting-cap=96 --probe-budget=256 --neighbors=16 --align-budget=512 \
  --limit=128 > expanded.jsonl
```

The sweep emits per-module summaries, all returned candidates, and the first stopping point of every watched case. The checked-in records retain the summaries and the watched pairs. Candidate IDs are canonicalized against LLVM's block order before matching the reference manifest.
