# SandboxIR rollback for one in-place merge

The probe uses the existing [branch-arms C example](../../examples/c/branch-arms.c). It moves both pure additions and one copy of the six matching `step` calls before the existing dispatch. Two selects supply the operands that differ. The original branch still routes to `finish_odd` or `finish_even`. SandboxIR tracks the instruction moves, select creation, operand changes, and deletion of the duplicate calls. Both measurement modes execute the same rewrite through SandboxIR's API. Clone mode applies it to a module copy with tracking disabled. Transaction mode tracks edits on the original module.

## Correctness checks

The runner exercises forced rejection and commit in both modes, with and without code generation. It uses LLVM verification and compares the complete printed IR byte for byte after rejection. It compares the committed candidate from each mode after stripping LLVM's printed predecessor comments. `CloneModule` can change the order of those comments even for unchanged functions. The rollback comparison includes the comments. The runner also verifies that the size gate commits the same candidate as explicit acceptance when the object is smaller, and compares stdout from the original and merged standalone examples for eight argument counts.

## Measurement method

The Release probe ran on AArch64 Linux with LLVM 23.1.6. It exercised both the standalone fixture and the same fixture linked with the previously collected SQLite translation unit from SPEC CPU 2026. Each condition used seven fresh processes, alternating mode order. Each process timed 1,000 standalone trials or 12 linked trials without code generation. With code generation each process timed one trial, emitting both original and candidate objects from disposable clones. Measured trials exercise the reject path, regardless of the byte delta.

Time is wall time per trial and includes cloning or recording edits, verification of the candidate module, and discarding or reverting it. It excludes process startup, input parsing, and initial and final verification. Peak RSS is the process high-water mark up to the end of the trial, including startup and parsing. The [raw results](results.jsonl) include separate phase timings, process wall time, peak RSS, and the measured text sizes.

## Results

All rejection checks restored the original printed IR byte for byte. Clone and SandboxIR produced the same candidate in the cross-mode comparison and the same 32-byte text saving. The standalone object's text shrank from 252 to 220 bytes. The linked module contained 1,346 functions and its text shrank from 518,256 to 518,224 bytes.

Each cell is the median across seven processes.

| Input | AArch64 code generation | Clone time per trial | SandboxIR time per trial | Clone peak RSS | SandboxIR peak RSS |
|---|---|---:|---:|---:|---:|
| Standalone, 5 functions | Off | 0.0342 ms | 0.0148 ms | 49.0 MiB | 48.9 MiB |
| Standalone, 5 functions | On | 4.49 ms | 4.36 ms | 58.3 MiB | 58.3 MiB |
| Linked with SQLite, 1,346 functions | Off | 172.55 ms | 19.55 ms | 151.3 MiB | 82.7 MiB |
| Linked with SQLite, 1,346 functions | On | 5.194 s | 5.016 s | 305.6 MiB | 273.5 MiB |

Without object emission on the linked module, SandboxIR made the trial **8.8× as fast** and cut peak RSS by **45%**. The clone path spent a median 121 ms creating the speculative clone and 30 ms in cleanup after rejection. SandboxIR spent about 0.03 ms rewriting and reverting. Whole-module verification accounted for nearly all of the remaining 19.55 ms.

With object emission the linked-module trial was **3.4% shorter** and peak RSS dropped **10.5%**. Emitting the two objects took about five seconds in either mode. The standalone timings with code generation overlapped across samples. The initial standalone samples inherited a peak-RSS floor from the Python launcher after it read the linked IR for verification. I reran the standalone samples in a clean invocation. The runner now samples before loading any large IR dumps.

This experiment isolates the backup and rollback mechanism around a fixture-specific instruction rewrite. Extending it to the production path requires tracking CFG and helper mutations and handling LLVM cleanup passes. The absolute timing also depends on the cost of emitting the baseline object, which could be amortized across multiple trials against the same input.

The standalone probe defaults to SandboxIR. Its `--mode=clone` option is the experimental control. The MergeReg CLI uses its general clone-based rewrite. A production switch to SandboxIR requires transactional coverage of that same rewrite, including the CFG changes and cleanup, so both modes can be compared on equivalent transformations before switching.

## Reproduce

From the MergeReg directory on AArch64 Linux with LLVM 23.1.6 installed, build the standalone probe and supply the original SQLite bitcode from the first SPEC study to reproduce both module sizes. The output directory and bitcode path below are examples.

```sh
llvm_config=/usr/lib/llvm-23/bin/llvm-config
cmake -G Ninja -S experiments/sandboxir -B /tmp/sandboxir-build \
  -DCMAKE_BUILD_TYPE=Release -DLLVM_DIR="$("$llvm_config" --cmakedir)"
cmake --build /tmp/sandboxir-build
python3 experiments/sandboxir/study.py /tmp/sandboxir-build/sandbox-merge \
  "$("$llvm_config" --bindir)" --background /path/to/sqlite3.bc > sandboxir-results.jsonl
```

Omit `--background` for a standalone-only run. The runner exits with an error if a rollback, commit, size decision, or execution comparison fails.
