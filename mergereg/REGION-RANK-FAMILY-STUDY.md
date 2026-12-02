# Boundary Family Caps for SPEC Region Ranking

The experiment reruns the existing SPEC CPU 2026 ranker comparison with a limit on similar boundary variants. It uses the same 83 watched pairs, 16 known normal LCS wins, 22 bitcode inputs, LLVM 23.1.6, and AArch64 size verification as the original comparison. The cap applies after lookup, at the per-region neighbor shortlist and the module alignment shortlist. Final ranking uses the existing score and the same output limits. [Original comparison](REGION-RANK-STUDY.md)

## Family and budget

A partial region's seed is its block with the largest instruction payload. Ties follow module block order. A pair's family is the unordered pair of seeds. A whole function has a separate family key from the partial region around its entry. Once the shortlist has admitted the configured number of variants from a family, further variants are deferred until the round-robin selection has considered the other families. Deferred candidates can backfill unused slots. The cap changes who receives a slot while preserving the alignment budget.

I tried three scopes.

- **All shapes** groups boundary variants around the same two seeds.
- **Windows only** applies the cap to pairs with at least one generic CFG window. Structured arms, loop variants, whole functions, and individual blocks retain their normal selection priority.
- **Same size** counts variants separately when either side has a different block count. This preserves distinct boundary sizes within a seed family.

At the default budget each region can shortlist eight neighbors, and each module can align 128 pairs and return 32. At the expanded budget the limits are 16, 512, and 128. The posting limits are the same as in the previous comparison. Cap zero reproduces the uncapped rankings and watched-case outcomes. [Budget definitions](REGION-RANK-STUDY.md#setup)

## Results

| Family cap | Default shingle | Default MinHash | Expanded shingle | Expanded MinHash |
| --- | --- | --- | --- | --- |
| Uncapped | 6 | 6 | 7 | 7 |
| All shapes, 1 | 4 (−L3, −T8) | 3 (−L3, −T5, −T8) | 4 (−L3, −T8, −T9) | 4 (−T5, −T8, −T9) |
| All shapes, 2 | 5 (−L3) | 5 (−L3) | 5 (−L3, −T9) | 6 (+F1, −L3, −T9) |
| All shapes, 3 | 6 | 6 | 6 (−T9) | 6 (−T9) |
| Windows only, 1 | 6 | 6 | 7 | 7 |
| Windows only, 2 | 6 | 6 | 7 | 7 |
| Same size, 1 | 6 | 6 | 7 | 7 |
| Same size, 2 | 6 | 6 | 7 | 7 |

Each cell counts known wins confirmed by replay through the AArch64 size gate. The signs show changes from the uncapped run at that budget and index. Per-index lookup work matched the baseline at both budgets. Each index aligned 2,688 pairs in the default sweep and 10,752 in the expanded sweep, across all 22 modules. [Per-pair outcomes and counters](REGION-RANK-FAMILY-STATS.jsonl)

The only newly recovered win was **FLAC F1** with MinHash at the expanded budget and an all-shapes cap of two. It ranked fifth in its module and saved the reference **8 bytes**. The same setting dropped LBM L3 (112 bytes) and ASTC T9 (16 bytes) at the module alignment shortlist. FLAC F5 and F6 stayed outside the returned shortlist in every capped run. No ABC win entered the returned shortlist. Under the expanded all-shapes cap of one, ABC A6 advanced from the alignment cutoff to final rank 307 with shingles and 285 with MinHash, outside the 128-pair output limit.

The all-shapes cap can give a larger boundary priority over a smaller, more profitable one around the same seed. The narrower scopes preserved all baseline wins across both budgets, but the FLAC and ABC cases still needed better priority within their shortlists. Keep the cap opt-in. A follow-up can test how the shortlist values canonical boundaries and estimated interface cost, using held-out pairs to decide whether changes improve recall.

## Reproduce

From the MergeReg directory, use the existing sweep script with a family cap. `--family-scope` takes `all`, `windows`, or `same-size`. The compact records include all 83 watched cases for each configuration, including the stage reached by each pair.

```sh
python3 experiments/rank-sweep.py build/mergereg /path/to/first /path/to/followup \
  --family-cap=2 --family-scope=all \
  --posting-cap=96 --probe-budget=256 --neighbors=16 --align-budget=512 --limit=128
```
