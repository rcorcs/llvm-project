import argparse
import concurrent.futures
import json
import re
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument("project", type=Path)
parser.add_argument("binary", type=Path)
parser.add_argument("llvm_bin", type=Path)
parser.add_argument("work", type=Path)
parser.add_argument("--jobs", type=int, default=4)
args = parser.parse_args()
target = "aarch64-unknown-linux-gnu"
cases = []

for study, log, directory in [
    ("first", "SPEC2026-LOOP-LATCH-STATS.jsonl", "mergereg-spec2026"),
    ("followup", "SPEC2026-MANUAL-FOLLOWUP-STATS.jsonl", "mergereg-spec2026-followup"),
]:
    seen = set()
    for line in (args.project / log).read_text().splitlines():
        row = json.loads(line)
        if row.get("run_type", "merge") != "merge" or row.get("loop_latch", "enabled") != "enabled":
            continue
        case = row["case"]
        if case in seen:
            continue
        seen.add(case)
        module = row["module"]
        benchmark = row.get("benchmark") or {
            "flac": "817.flac_s", "zstd": "777.zstd_r", "sqlite3": "708.sqlite_r"
        }[module.split("_")[0]]
        cases.append(dict(study=study, case=case, benchmark=benchmark, module=module,
            source=row.get("source"), left=row["left"], right=row["right"],
            input=args.work / directory / (module + ".bc")))
    assert len(seen) == (23 if study == "first" else 60), (study, len(seen))

for name, source, left, right in [
    ("whole-functions", "c/whole-functions.c", "encode", "decode"),
    ("branch-arms", "c/branch-arms.c", "branch_arms:if.then", "branch_arms:if.else"),
    ("sequential", "c/sequential.c", "sequential:if.then", "sequential:if.then3"),
    ("loop-regions", "llvm/loop-regions.ll", "left:head,body", "right:head,body"),
    ("multiple-entries", "llvm/multiple-entries.ll", "routes:pre_a,a", "routes:pre_b,b"),
    ("mixed-granularity", "llvm/mixed-granularity.ll", "small", "larger:body"),
]:
    path = args.project / "examples" / source
    if path.suffix == ".c":
        ir = args.work / (name + ".ll")
        subprocess.run([args.llvm_bin / "clang", "-O1", "-fno-discard-value-names",
            "-S", "-emit-llvm", path, "-o", ir], check=True)
        path = ir
    cases.append(dict(study="example", case=name, module=name, left=left,
        right=right, source=source, input=path))

for module, name, left, right in [
    ("regions", "diamond", "diamond:left", "diamond:right"),
    ("regions", "sequential", "sequential:one", "sequential:two"),
    ("regions", "whole", "first", "second"),
    ("regions", "cross", "loop_a:head,body", "loop_b:head,body"),
    ("regions", "mixed", "first", "loop_b:body"),
    ("regions", "multi", "multi:pre_a,a", "multi:pre_b,b"),
    ("regions", "partial-profit", "profitable_a:0", "profitable_b"),
    ("regions", "whole-profit", "profitable_a", "profitable_b"),
    ("regions", "invalid-disconnected", "loop_a:entry,body", "first"),
    ("regions", "invalid-overlap", "diamond:left", "diamond:left"),
    ("alignment", "shift", "shift_a", "shift_b"),
    ("alignment", "operand", "operand_a", "operand_b"),
    ("loop-latch", "latch", "left:loop", "right:loop"),
    ("loop-latch", "latch-in-place", "predictor:odd.loop", "predictor:even.loop"),
    ("loop-latch", "latch-entry-runs", "predictor:odd.preheader,odd.loop", "predictor:even.preheader,even.loop"),
]:
    cases.append(dict(study="regression", case=name, module=module, left=left,
        right=right, input=args.project / "tests" / (module + ".ll")))

def measure(job):
    case, aligner, force = job
    row = {k: v for k, v in case.items() if k != "input"}
    command = [args.binary, case["input"], "--left=" + case["left"],
        "--right=" + case["right"], "--alignment=" + aligner, "--size-target=" + target,
        "--share-loop-latch", "--merge-stats", "-o", "/dev/null"]
    if force:
        command.append("--force")
    run = subprocess.run(command, text=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    row.update(alignment=aligner, force=force, exit=run.returncode, stats=[])
    messages = []
    for line in run.stderr.splitlines():
        if line.startswith("mergereg-stats: "):
            row["stats"].append(json.loads(line.removeprefix("mergereg-stats: ")))
        else:
            messages.append(line)
    row["result"] = "\n".join(messages).removeprefix("mergereg: ")
    result = re.fullmatch(r"(merged|rejected by size model) \((\d+) -> (\d+) text bytes\)", row["result"])
    if result:
        row.update(original_text_bytes=int(result[2]), candidate_text_bytes=int(result[3]))
        estimates = next(s for s in row["stats"] if s["phase"] == "size-estimates")
        row.update({k: v for k, v in estimates.items() if k != "phase"})
    return row

jobs = [(case, aligner, force) for case in cases for force in (False, True)
    for aligner in ("lcs", "run-aware", "positional")]
with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
    for row in pool.map(measure, jobs):
        print(json.dumps(row, separators=(",", ":")), flush=True)
