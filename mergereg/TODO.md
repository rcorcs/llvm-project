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

- [ ] Discover candidate pairs automatically, starting with branch arms, then regions elsewhere in a function and across functions.
- [ ] Support multiple profitable, non-overlapping merges in one run. Recompute affected candidates after each accepted rewrite.
- [ ] Merge three or more regions into one shared body in a single transformation. Align the regions as a group, route each variant to its own continuation, and evaluate profitability for the group.
- [ ] Expose the merge engine as an LLVM pass so it can be tested in a code-size optimization pipeline.

## Verify and evaluate

- [ ] Add differential tests for loop-carried PHIs, repeated region entry, and live-outs used along different exits.
- [ ] Preserve debug locations and scope information through outlining and sharing.
- [ ] Measure object text size, linked binary size, compile time, and runtime on larger inputs. Compare with the unmodified LLVM pipeline and, where practical, the HyFM and HyBF implementations.
