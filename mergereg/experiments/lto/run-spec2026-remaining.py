"""Run the remaining SPEC CPU 2026 programs in estimated build-cost order."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory


# One entry per program. Source footprint is the initial proxy for build cost,
# with larger or known expensive Full LTO workloads placed toward the end.
QUEUE = (
    "881.neutron_s", "811.tealeaf_s", "800.pot3d_s", "820.cloverleaf_s",
    "749.fotonik3d_r", "748.flightdm_r", "767.nest_r", "736.ocio_r",
    "708.sqlite_r", "710.omnetpp_r", "709.cactus_r", "734.vpr_r",
    "838.diamond_s", "727.cppcheck_r", "772.marian_r", "722.palm_r",
    "846.minizinc_s", "765.roms_r", "714.cpython_r", "737.gmsh_r",
    "753.ns3_r", "735.gem5_r", "729.abc_r", "766.femflow_r", "721.gcc_r",
    "723.llvm_r",
)
# The larger Full LTO links can exhaust guest memory when built together.
PARALLEL_PROFILES = {"881.neutron_s", "811.tealeaf_s", "800.pot3d_s", "820.cloverleaf_s"}
PROFILES = {
    "stock": ("baseline", "current", "whole-functions", "any-region"),
    "hyfm-hybf": ("hyfm-hybf", "current", "whole-functions", "any-region"),
    "reference": ("mergereg", "reference", "whole-functions", "branches"),
    "reference-general": ("mergereg", "reference", "whole-functions", "any-region"),
    "hyfm-general": ("mergereg", "hyfm", "whole-functions", "any-region"),
    "general": ("mergereg", "current", "any-region", "any-region"),
}


def run_profile(args, benchmark, variant):
    profile, search, start, end = PROFILES[variant]
    output = args.work / benchmark / variant
    output.mkdir(parents=True, exist_ok=True)
    result = output / "result.json"
    previous = json.loads(result.read_text()) if result.is_file() else None
    if previous and previous["validated"]:
        return True
    if args.missing_only and previous:
        return False
    if args.retry_killed_links:
        if not previous or previous["text_bytes"] is not None:
            return False
        link_killed = previous.get("link_killed")
        if link_killed is None:
            link_killed = any("unable to execute command: Killed" in log.read_text(errors="replace")
                              for log in output.glob("make-*.out"))
        if not link_killed:
            return False
    runner = Path(__file__).with_name("run-spec2026.py")
    with TemporaryDirectory(prefix=f"{variant}-", dir=args.scratch) as scratch:
        work = Path(scratch) / "run"
        command = [
            sys.executable, str(runner), "--spec-root", str(args.spec_root),
            "--llvm-bin", str(args.llvm_bin), "--plugin", str(args.plugin),
            "--hybrid-plugin", str(args.hybrid_plugin), "--work", str(work),
            "--size", "test", "--profile", profile, "--search", search,
            "--start-phase", start, "--end-phase", end, "--batch-size", "256",
            "--attempts-per-candidate", "2", "--jobs", str(args.jobs), benchmark,
        ]
        if args.fc:
            command.extend(("--fc", str(args.fc)))
        with (output / "runner.log").open("w") as log:
            run = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT)
        for log in (work / profile).glob(f"{benchmark}-*.log"):
            shutil.move(log, output / log.name)
        # Preserve diagnostic compiler output on a failed build.
        make_logs = sorted(work.rglob("make*.out")) if run.returncode else []
        records = work / "results.jsonl"
        if records.is_file() and records.stat().st_size:
            row = json.loads(records.read_text().splitlines()[-1])
        else:
            row = dict(benchmark=benchmark, profile=profile, size="test",
                       validated=False, text_bytes=None, lto=[],
                       failure="SPEC runner did not write a result")
        row["variant"] = variant
        if row["text_bytes"] is None:
            row["link_killed"] = any("unable to execute command: Killed" in log.read_text(errors="replace")
                                     for log in make_logs)
        for index, log in enumerate(make_logs):
            shutil.move(log, output / f"make-{index}.out")
    pending = output / "result.pending"
    pending.write_text(json.dumps(row, sort_keys=True) + "\n")
    pending.replace(result)
    print(f"{benchmark} {variant} {row['text_bytes']} "
          f"{'validated' if row['validated'] else 'failed'}", flush=True)
    return row["validated"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("spec-root", "llvm-bin", "plugin", "hybrid-plugin", "work", "scratch"):
        parser.add_argument(f"--{option}", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=2)
    parser.add_argument("--serial", action="store_true", help="Build one profile at a time")
    parser.add_argument("--fc", type=Path)
    parser.add_argument("--variant", action="append", choices=PROFILES)
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--missing-only", action="store_true",
                           help="Attempt only profiles with no saved result")
    selection.add_argument("--retry-killed-links", action="store_true",
                           help="Retry profiles whose previous compiler driver reported a killed link")
    parser.add_argument("benchmarks", nargs="*", metavar="benchmark")
    args = parser.parse_intermixed_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    benchmarks = args.benchmarks or QUEUE
    unknown = {name for name in benchmarks
               if not re.fullmatch(r"[0-9]{3}\.[A-Za-z0-9_]+", name)
               or not (args.spec_root / "benchspec" / "CPU" / name).is_dir()}
    if unknown:
        parser.error(f"unknown queue entries: {', '.join(sorted(unknown))}")
    args.work.mkdir(parents=True, exist_ok=True)
    args.scratch.mkdir(parents=True, exist_ok=True)
    failed = False
    for benchmark in benchmarks:
        print(f"Starting {benchmark}", flush=True)
        variants = args.variant or tuple(PROFILES)
        parallel = benchmark in PARALLEL_PROFILES and not (args.serial or args.retry_killed_links)
        workers = 3 if parallel else 1
        with ThreadPoolExecutor(max_workers=workers) as workers:
            results = list(workers.map(lambda variant: run_profile(args, benchmark, variant), variants))
        print(f"Finished {benchmark} ({sum(results)}/{len(results)} validated)", flush=True)
        failed |= not all(results)
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
