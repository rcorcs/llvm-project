# Worked MergeReg examples

The C programs are compiled to LLVM IR with Clang at `-O1`. The hand-written LLVM examples show region boundaries and PHI nodes directly. Each program prints computed values, a trace of side effects, or both.

## Run

Build MergeReg with LLVM 23.1.6 or a newer LLVM 23 release, then run this from the `mergereg` directory.

```sh
sh examples/run.sh build/mergereg build/examples
```

The runner uses the tools returned by `llvm-config --bindir`. Set `LLVM_BIN` to the LLVM 23 binary directory if your default LLVM installation differs. The runner measures text sections for Clang's host target, verifies both IR versions with `opt`, and compares their output with `lli` for 0 through 7 extra command-line arguments.

Each example's output directory contains `input.ll`, the size-gated `gated.ll`, and `outputs.tsv` with the common program output. Rejected cases also contain `forced.ll` for inspecting the shared instructions. The logs record the merge decisions.

## Results

Measured with LLVM 21.1.8 on `arm64-apple-darwin25.5.0`. Text sizes are for the entire example object before linking, in bytes. The call counts are static call sites to `@step`. For rejected cases, these counts refer to the forced rewrite. The original and inspected program printed the same output for all eight inputs in every example.

| Source | Region pair | Original → size-gated candidate | Decision | Forced candidate | `@step` sites |
| --- | --- | ---: | --- | ---: | ---: |
| [C whole functions](c/whole-functions.c) | `encode` and `decode` | 228 → 216 | Accepted | — | 12 → 6 |
| [C branch arms](c/branch-arms.c) | `branch_arms:if.then` and `branch_arms:if.else` | 264 → 232 | Accepted | — | 12 → 6 |
| [C sequential regions](c/sequential.c) | `sequential:if.then` and `sequential:if.then3` | 216 → 296 | Rejected | 296 | 12 → 6 |
| [LLVM cross-function loops](llvm/loop-regions.ll) | `left:head,body` and `right:head,body` | 220 → 400 | Rejected | 448 | 2 → 1 |
| [LLVM multiple entries](llvm/multiple-entries.ll) | `routes:pre_a,a` and `routes:pre_b,b` | 160 → 344 | Rejected | 360 | 2 → 1 |
| [LLVM mixed granularity](llvm/mixed-granularity.ll) | `small` and `larger:body` | 220 → 260 | Rejected | 260 | 8 → 4 |

Rejected runs return the original module. The forced mode can also retain shorter instruction runs, so its candidate can differ from the one the size gate rejected.

With two extra arguments, both C sequential regions execute in order and print the same trace, `2540260545`. With three extra arguments, the LLVM loop example prints `81 375 112493`, exercising the left early exit and the right normal exit.

## What the branch merge emits

The original C branch contains two six-call sequences. In the merged IR, the condition selects the two differing operands, the six calls execute in the shared block, and control then goes to the original arm's finish routine. This abridged excerpt shows the differing operands and the first shared calls.

```llvm
%merge.operand4.i = select i1 %tobool.not.not, i32 23, i32 7
%merge.operand.i = select i1 %tobool.not.not, i32 3, i32 1
%add.i = add i32 %x, %merge.operand.i
call fastcc void @step(i32 noundef %add.i)
call fastcc void @step(i32 noundef %merge.operand4.i)
call fastcc void @step(i32 noundef 11)
```

The whole-function example uses the same idea across two entry points. Both wrappers tail-call an internal body. That body selects the first multiplier, 3 or 5, and executes the shared six-call sequence.
