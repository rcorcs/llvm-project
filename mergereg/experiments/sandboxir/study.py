import argparse
import itertools
import json
import platform
from pathlib import Path
import re
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser()
parser.add_argument("probe", type=Path)
parser.add_argument("llvm_bin", type=Path)
parser.add_argument("--background", type=Path, help="Bitcode to link alongside the fixture")
parser.add_argument("--samples", type=int, default=7)
args = parser.parse_args()
if args.samples < 1:
    parser.error("--samples must be positive")
fixture = Path(__file__).resolve().parents[2] / "examples/c/branch-arms.c"
modes = ("clone", "sandbox")


def output(*command):
    return subprocess.check_output(command)


def emit(record):
    print(json.dumps(record, separators=(",", ":")), flush=True)


def without_predecessor_comments(ir):
    # CloneModule can preserve the same CFG with a different use-list order.
    return re.sub(rb"^(\S[^\n]*:)[ \t]+; preds =[^\n]*$", rb"\1", ir, flags=re.M)


def run(probe_input, mode, codegen, *options):
    command = [args.probe, probe_input, "--mode=" + mode, *options]
    if codegen:
        command.append("--codegen")
    start = time.perf_counter()
    stats = json.loads(output(*command))
    stats["process_ms"] = (time.perf_counter() - start) * 1000
    return stats


with tempfile.TemporaryDirectory(prefix="mergereg-sandbox-") as directory:
    work = Path(directory)
    small = work / "standalone.bc"
    output(args.llvm_bin / "clang", "-O1", "-fno-discard-value-names",
           "-emit-llvm", "-c", fixture, "-o", small)
    inputs = {"standalone": small}
    if args.background:
        linked = work / "linked.bc"
        output(args.llvm_bin / "llvm-link", small, args.background, "-o", linked)
        inputs["linked"] = linked
    emit(dict(kind="environment", machine=platform.machine(), release=platform.release(),
              llvm=output(args.llvm_bin / "llvm-config", "--version").decode().strip(),
              background=args.background.name if args.background else None))

    # Start the timed processes before loading the large IR dumps used below.
    # On Linux a child can inherit a peak-RSS floor from the process launching it.
    for codegen, (name, path) in itertools.product((False, True), inputs.items()):
        trials = 1 if codegen else (1000 if name == "standalone" else 12)
        for sample in range(args.samples):
            for mode in modes if sample % 2 == 0 else reversed(modes):
                stats = run(path, mode, codegen, "--trials=" + str(trials))
                emit(dict(kind="sample", input=name, codegen=codegen, mode=mode,
                          sample=sample, trials=trials, **stats))

    final = work / "final.ll"
    candidate = work / "candidate.ll"
    for name, path in inputs.items():
        original = output(args.llvm_bin / "llvm-dis", path, "-o", "-")
        reference = None
        text_sizes = None
        for mode, codegen in itertools.product(modes, (False, True)):
            rejected = run(path, mode, codegen, "--output=" + str(final),
                           "--candidate-output=" + str(candidate))
            transformed = candidate.read_bytes()
            assert not rejected["kept"] and final.read_bytes() == original, (name, mode, codegen)
            assert transformed != original
            if reference is None:
                reference = without_predecessor_comments(transformed)
            assert without_predecessor_comments(transformed) == reference, (name, mode, codegen)

            accepted = run(path, mode, codegen, "--decision=accept", "--output=" + str(final))
            assert accepted["kept"] and final.read_bytes() == transformed, (name, mode, codegen)
            if codegen:
                sizes = (rejected["before_text_bytes"], rejected["candidate_text_bytes"])
                if text_sizes is None:
                    text_sizes = sizes
                assert text_sizes == sizes == (accepted["before_text_bytes"], accepted["candidate_text_bytes"])
                gated = run(path, mode, codegen, "--decision=size", "--output=" + str(final))
                assert gated["kept"] == (sizes[1] < sizes[0])
                assert final.read_bytes() == (transformed if gated["kept"] else original)
        if name == "standalone":
            body = reference.split(b"define dso_local void @branch_arms(", 1)[1].split(b"\n}", 1)[0]
            assert body.count(b"call fastcc void @step(") == 6
            for count in range(8):
                argv = ["x"] * count
                assert output(args.llvm_bin / "lli", path, *argv) == output(args.llvm_bin / "lli", candidate, *argv)
        emit(dict(kind="checked", input=name, bitcode_bytes=path.stat().st_size,
                  functions=sum(line.startswith(b"define ") for line in original.splitlines()),
                  before_text_bytes=text_sizes[0], candidate_text_bytes=text_sizes[1]))
