# MergeReg TODO

## Reduce merge overhead

- [ ] Compare the original and merged ARM64 assembly for the four rejected [worked examples](examples/README.md). Measure the costs of routing branches, argument setup, and live-out spills separately.
- [ ] Keep in-place live-outs in SSA where possible. Start with the sequential and multi-entry examples, where rebuilding control flow can introduce stack traffic.
- [ ] Simplify entry and exit dispatch when the selector is already known on the incoming edge. Check whether sequential regions can still execute twice and branch arms still select the correct continuation.
- [ ] Improve the early profitability estimate using operand selection, live-out transport, and helper or wrapper overhead. Compare its decisions with the object-size check.
- [ ] Validate the AArch64 TTI rejection threshold in shadow mode on independent benchmarks. Track missed text savings and measure code-generation time before enabling the filter. See the [TTI profitability study](TTI-COST-STUDY.md).
- [x] [Prototype SandboxIR rollback for one in-place merge](experiments/sandboxir/README.md). Check rollback equivalence, time, and peak memory against module cloning, with and without code generation.
- [ ] Design transactional coverage for the existing general merge path, including CFG edits, helper creation and deletion, and cleanup. Compare it against module cloning before switching production to SandboxIR.

## Find and apply more merges

- [x] Add a read-only ranker for same-function and cross-function region pairs. Compare shingle postings with MinHash/LSH at matched budgets. See the [SPEC ranker comparison](REGION-RANK-STUDY.md).
- [ ] Improve shortlist coverage on FLAC and ABC by comparing the number of distinct parent or boundary families that reach alignment.
- [x] Run a whole-function, conditional-branch, and general-region search in Full LTO. Apply multiple non-overlapping pairs per object trial and refresh the search after accepted batches within the phase budget.
- [x] Remove dead local whole-function wrappers when their direct callers can use the shared implementation.
- [x] Screen standalone candidates on affected functions, then verify profitable batches against complete-module object text.
- [x] Rerank after accepted whole-function batches and measure reuse of already merged helpers on ABC. [ABC follow-up](experiments/lto/SPEC2026-STANDALONE.md#abc-follow-up-with-whole-function-reranking)
- [x] Remove Full LTO size cutoffs and module-wide trial budgets. Give merged candidates fresh attempts and validate the standalone ABC result. [Per-candidate experiment](experiments/lto/SPEC2026-STANDALONE.md#abc-follow-up-with-per-candidate-attempts)
- [x] Audit the archived ABC HyFM pairs against MergeReg for retrieval, legality, and native text cost. [ABC gap audit](experiments/lto/SPEC2026-ABC-GAP.md)
- [ ] Recover branch or block identities for exact HyBF replays on ABC, including branch-region replication. The archived log identifies only parent functions.
- [ ] Merge three or more regions into one shared body in a single transformation. Align the regions as a group, route each variant to its own continuation, and evaluate profitability for the group.
- [x] Expose the merge engine at the end of LLVM's Full LTO pipeline and add a SPEC runner. [Setup](experiments/lto/README.md)

## Verify and evaluate

- [x] Recover the five NAMD `ComputeNonbondedUtil` merges. Complete-block alignment with shared PHI state now saves 14,048 bytes in validated Full LTO, ahead of HyFM+HyBF's 11,540 bytes. [Replay findings](experiments/lto/README.md)
- [ ] Check complete-block alignment on the wider SPEC cohort before making it the default for whole-function pairs.
- [ ] Add differential tests for loop-carried PHIs, repeated region entry, and live-outs used along different exits.
- [ ] Preserve debug locations and scope information through outlining and sharing.
- [ ] Measure object text size, linked binary size, compile time, and runtime on larger inputs. Compare with the unmodified LLVM pipeline and, where practical, the HyFM and HyBF implementations.
