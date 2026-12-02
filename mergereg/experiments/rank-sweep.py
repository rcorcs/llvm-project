"""Compare MergeReg retrieval strategies on the existing SPEC pair manifest."""

import argparse
import json
from collections import defaultdict
from pathlib import Path
import re
import subprocess
import tempfile
import time


def emit(record):
    print(json.dumps(record, separators=(",", ":")), flush=True)


def run_ranker(args, source, index, manifest):
    command = [
        args.binary, source, "--rank-candidates=" + index,
        "--share-loop-latch", "--alignment=lcs", "--rank-watch=" + str(manifest),
    ]
    for name in ("max_blocks", "posting_cap", "probe_budget", "neighbors",
                 "align_budget", "limit", "family_cap"):
        command.append("--rank-" + name.replace("_", "-") + "=" + str(getattr(args, name)))
    if args.family_scope != "all":
        command.append("--rank-family-scope=" + args.family_scope)
    if args.cost_aware:
        command.append("--rank-cost-aware")
    start = time.perf_counter()
    completed = subprocess.run(command, check=True, text=True, capture_output=True)
    elapsed_ms = (time.perf_counter() - start) * 1000
    rows = [json.loads(line) for line in completed.stdout.splitlines()]
    rows[0]["wall_ms"] = elapsed_ms
    return rows


def verify_merge(args, source, candidate):
    run = subprocess.run(
        [args.binary, source, "--left=" + candidate["left"],
         "--right=" + candidate["right"], "--share-loop-latch", "--alignment=lcs",
         "--size-target=aarch64-unknown-linux-gnu", "-o", "/dev/null"],
        text=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
    )
    result = run.stderr.strip().removeprefix("mergereg: ")
    sizes = re.fullmatch(r"(merged|rejected by size model) \((\d+) -> (\d+) text bytes\)", result)
    return {
        "result": result,
        "bytes_saved": int(sizes[2]) - int(sizes[3]) if sizes else None,
        "exit": run.returncode,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("first", type=Path, help="Directory of bitcode for the first SPEC study")
    parser.add_argument("followup", type=Path, help="Directory of bitcode for the follow-up study")
    for name, default in (("max-blocks", 8), ("posting-cap", 64),
                          ("probe-budget", 128), ("neighbors", 8),
                          ("align-budget", 128), ("limit", 32), ("family-cap", 0)):
        parser.add_argument("--" + name, type=int, default=default)
    parser.add_argument("--family-scope", choices=("all", "windows", "same-size"), default="all")
    parser.add_argument("--cost-aware", action="store_true")
    args = parser.parse_args()

    data = Path(__file__).resolve().parents[1] / "TTI-COST-STATS.jsonl"
    modules = defaultdict(list)
    with data.open() as file:
        for line in file:
            row = json.loads(line)
            if row["study"] in ("first", "followup") and not row["force"] and row["alignment"] == "lcs":
                modules[row["study"], row["module"]].append(row)
    expected = sum(len(cases) for cases in modules.values())
    if expected != 83:
        raise ValueError(f"expected 83 SPEC cases, got {expected}")

    budget = {key: val for key, val in vars(args).items() if type(val) is int}
    emit(dict(kind="configuration", budget=budget, modules=len(modules),
              cases=expected, alignment="lcs", share_loop_latch=True,
              family_scope=args.family_scope, cost_aware=args.cost_aware))
    with tempfile.TemporaryDirectory(prefix="mergereg-rank-") as directory:
        manifest = Path(directory) / "watch.json"
        for (study, module), cases in sorted(modules.items()):
            root = args.first if study == "first" else args.followup
            source = root / (module + ".bc")
            originals = {row["case"]: row for row in cases}
            manifest.write_text(json.dumps([
                dict(id=row["case"], left=row["left"], right=row["right"]) for row in cases
            ]))
            verified = {}
            summaries = []
            for index in ("shingle", "minhash"):
                rows = run_ranker(args, source, index, manifest)
                summaries.append(rows[0])
                candidates = {row["rank"]: row for row in rows if row["kind"] == "candidate"}
                watched = {row["id"] for row in rows if row["kind"] == "watch"}
                if watched != originals.keys():
                    raise ValueError(f"incomplete watch results for {study}/{module}/{index}")
                for row in rows:
                    record = dict(study=study, module=module, index=index, **row)
                    if row["kind"] == "watch":
                        baseline = originals[row["id"]]
                        original = baseline.get("original_text_bytes")
                        candidate = baseline.get("candidate_text_bytes")
                        saving = original - candidate if original is not None else None
                        record.update(benchmark=baseline["benchmark"],
                                      reference_bytes_saved=saving,
                                      reference_result=baseline["result"])
                        if saving is not None and saving > 0 and row["stage"] == "found":
                            finalist = candidates[row["rank"]]
                            key = finalist["left"], finalist["right"]
                            if key not in verified:
                                verified[key] = verify_merge(args, source, finalist)
                            record["replay"] = verified[key]
                    emit(record)
            for field in ("regions", "eligible"):
                if summaries[0][field] != summaries[1][field]:
                    raise ValueError(f"index-dependent region universe for {study}/{module}")


if __name__ == "__main__":
    main()
