# ABC Full LTO search ablation

Both arms completed and passed the SPEC `test` workload. Reference search produced 5,788,932 linked text bytes, 41,924 fewer than current search and 18,592 fewer than archived HyFM+HyBF. It accepted 831 whole-function merges versus 476 for current search, while branch counts were 524 and 521. Reference search took about 15h 15m to build versus 9h 08m for current search. [Final comparison](spec2026-abc-search-ab-table.md) · [Raw SPEC records](spec2026-abc-search-ab-results.jsonl)

Both arms load only MergeReg on ABC under LLVM 23.1.6 AArch64 Full LTO. Both stop after whole functions and branches. Both use the current pair lowerer, scoped native screen, and a complete-module AArch64 object-size gate. The comparison target is the archived, validated HyFM-plus-HyBF executable at **5,807,524 linked text bytes**, versus **5,898,332** for archived stock Full LTO. [Archived controls](SPEC2026-STANDALONE.md#abc-follow-up-with-per-candidate-attempts)

The current arm uses the existing fingerprint ranking, candidate attempts, and branch search. The reference arm uses HyFM's matcher queue directly, including its one outgoing partner per anchor and reinsertion of accepted helpers. It uses a singleton whole-function object check so the matcher sees each acceptance immediately. The current arm can stage up to 256 pairs in its whole-function check. Both use the same branch batching policy and size threshold. The reference branch agenda uses the HyBF port's read-only CFM and SEME candidates in post-order. The native gate and MergeReg's scheduling decide which candidates commit. HyBF's own TTI-based choice between rewrites is part of its original transformation policy. CFM matches requiring replication are flagged because the MergeReg lowerer stays fixed.

## Read-only stock snapshot

| Whole-function search | Candidate pairs | Recovered of 784 archived original-input HyFM pairs |
| --- | ---: | ---: |
| Current | 10,191 | 692 |
| HyFM matcher queue | 5,853 | 745 |

There were 670 archived pairs proposed by both searches, 22 by current only, and 75 by the reference queue only. This snapshot consumes the reference queue without accepting transformations. The actual apply run changes the IR and can add or remove subsequent opportunities.

On the same stock snapshot, the reference branch enumerator produced 64,000 direct proposals and flagged 453 requiring replication. The first 128 proposed selectors resolved against the stock module. Proposal counts include results from both CFM and SEME.

## Running and collecting the comparison

Configure with `-DMERGEREG_ENABLE_REFERENCE_SEARCH=ON`. Use a matching LLVM installation and a separate output root for each arm.

```sh
for search in current reference; do
  python3 experiments/lto/run-spec2026.py \
    --spec-root /path/to/suite --llvm-bin /usr/lib/llvm-23/bin \
    --plugin build/MergeRegLTO.so --work "/path/to/abc-search-ab/$search" \
    --size test --profile mergereg --search "$search" --end-phase branches \
    --attempts-per-candidate 2 --batch-size 256 729.abc_r
done
python3 experiments/lto/abc-search-ab-results.py \
  /path/to/abc-search-ab/current/results.jsonl \
  /path/to/abc-search-ab/reference/results.jsonl
```

The original outputs are under `/var/tmp/mergereg-search-ab/current` and `/var/tmp/mergereg-search-ab/reference` in the local AArch64 Linux VM. The result collector requires both SPEC validations to pass and checks the reported pass and phase order before comparing linked text.
