"""Add validated results to the SPEC CPU 2026 search comparison."""

import argparse
from collections import Counter
import json
from pathlib import Path
import runpy


ROOT = Path(__file__).resolve().parent
DATA = ROOT / "spec2026-search-variants-results.jsonl"
REPORT = ROOT / "SPEC2026-SEARCH-VARIANTS.md"
ARCHIVE = ROOT / "spec2026-hybrid-results.jsonl"

LABELS = {
    "731.astcenc_r": "ASTC", "777.zstd_r": "Zstandard", "817.flac_s": "FLAC",
    "782.lbm_r": "LBM", "801.xz_s": "XZ", "816.nab_s": "NAB",
    "707.ntest_r": "NTest", "750.sealcrypto_r": "SealCrypto", "854.graph500_s": "Graph500",
    "706.stockfish_r": "Stockfish", "803.sph_exa_s": "SPH-EXA", "857.namd_s": "NAMD",
    "881.neutron_s": "Neutron", "811.tealeaf_s": "TeaLeaf", "800.pot3d_s": "POT3D",
    "820.cloverleaf_s": "CloverLeaf", "749.fotonik3d_r": "Fotonik3D",
    "748.flightdm_r": "FlightDM", "767.nest_r": "NEST", "736.ocio_r": "OCIO",
    "708.sqlite_r": "SQLite", "710.omnetpp_r": "OMNeT++", "709.cactus_r": "Cactus",
    "734.vpr_r": "VPR", "838.diamond_s": "DIAMOND", "727.cppcheck_r": "Cppcheck",
    "772.marian_r": "Marian", "722.palm_r": "PALM", "846.minizinc_s": "MiniZinc",
    "765.roms_r": "ROMS", "714.cpython_r": "CPython", "737.gmsh_r": "Gmsh",
    "753.ns3_r": "ns-3", "735.gem5_r": "gem5", "729.abc_r": "ABC",
    "766.femflow_r": "FEMFlow", "721.gcc_r": "GCC", "723.llvm_r": "LLVM",
}
PROFILES = {
    "reference": ("Reference", "reference", ("whole-functions", "branches")),
    "reference-general": ("Reference + general", "reference", ("whole-functions", "branches", "any-region")),
    "hyfm-general": ("HyFM search + general", "hyfm", ("whole-functions", "any-region")),
}
COLUMNS = ("stock", "hyfm-hybf", *PROFILES)


def read(path):
    return [json.loads(line) for line in path.read_text().splitlines()]


def validate(row):
    variant = row["variant"]
    assert row["validated"] and row["size"] == "test" and row["text_bytes"] > 0
    if variant == "stock":
        assert row["profile"] == "baseline" and not row["lto"]
    elif variant == "hyfm-hybf":
        assert row["profile"] == "hyfm-hybf"
        assert tuple(item["pass"] for item in row["lto"]) == ("hyfm", "hybf") * len(row["binaries"])
    else:
        _, search, phases = PROFILES[variant]
        assert row["profile"] == "mergereg" and len(row["lto"]) == len(row["binaries"])
        for trial in row["lto"]:
            assert trial["search"] == search
            assert tuple(phase["phase"] for phase in trial["phases"]) == phases


def comparison(records, cases):
    archive = {(row["benchmark"], row["profile"]): row["text_bytes"]
               for row in read(ARCHIVE) if row["size"] == "test" and row["validated"]}

    def sizes(case):
        return [records[case, column]["text_bytes"] if (case, column) in records
                else archive[case, column] for column in COLUMNS]

    return [(LABELS[case], sizes(case)) for case in cases]


def ordered_cases(cases, queue):
    completed = set(cases)
    return [case for case in cases if case not in queue] + [case for case in queue if case in completed]


def write_report(records, cases, data, queue, attempts, active):
    def row(name, values):
        stock, *texts = values
        cells = [f"{stock-size:,} ({(stock-size)/stock:.2%})" for size in texts]
        return f"| {name} | {stock:,} | " + " | ".join(cells) + " |\n"

    previous = REPORT.read_text()
    methods = previous[previous.index("| MergeReg profile"):previous.index("## Linked text")]
    count = len(cases)
    report = f"""# Three MergeReg search profiles on SPEC CPU 2026

This comparison covers {count} distinct programs. The {3*count} MergeReg builds, {count} stock controls, and {count} HyFM+HyBF controls passed the SPEC test workload. Builds used LLVM 23.1.6 AArch64 Linux Full LTO with a common `--lto-O2` link setting. C and C++ use `-Os`. The Fortran-only programs use Flang's `-O2` and an unlimited stack for workload validation across all five configurations. HyFM+HyBF results combine validated archived runs and new runs.

""" + methods + """## Linked text saved against stock

Cells show bytes saved and their percentage of linked stock `.text`. Negative savings indicate growth. The total uses pooled bytes.

| Benchmark | Stock text bytes | HyFM+HyBF | Reference | Reference + general | HyFM search + general |
| --- | ---: | ---: | ---: | ---: | ---: |
"""
    for label, sizes in data:
        report += row(label, sizes)
    totals = [sum(column) for column in zip(*(sizes for _, sizes in data))]
    report += row(f"**Total ({count})**", totals)
    report += """
## Accepted merges and build time

| Benchmark | Profile | Linked text bytes | Whole | Dedicated branch | General | Build seconds |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
"""
    for case in cases:
        for variant, (label, _, _) in PROFILES.items():
            run = records[case, variant]
            counts = Counter()
            for trial in run["lto"]:
                for phase in trial["phases"]:
                    counts[phase["phase"]] += phase["merges"]
            phases = [str(counts.get(key, "—")) for key in ("whole-functions", "branches", "any-region")]
            report += (f"| {LABELS[case]} | {label} | {run['text_bytes']:,} | "
                       + " | ".join(phases) + f" | {run['build_seconds']:.1f} |\n")
    queued_results = [row for case in queue for row in attempts.get(case, {}).values()]
    validated = sum(row["validated"] for row in queued_results)
    report += f"""
## Remaining-program run order

The queue is ordered by estimated build cost, using source size and the known cost of the larger Full LTO builds. Each program uses one SPEC entry and five build configurations. The plot includes programs after all five results are validated.

The queue has {len(queued_results)} recorded results out of {len(queue) * len(COLUMNS)} configurations. Of those, {validated} passed validation.

Stock checks for later programs run when the VM has capacity. After the current jobs finish, the queue checks for missing attempts and retries linkers that were killed, one profile at a time.

| Position | SPEC entry | Status |
| ---: | --- | --- |
"""
    for position, case in enumerate(queue, start=1):
        attempted = attempts.get(case, {})
        validated_count = sum(row["validated"] for row in attempted.values())
        if case in cases:
            status = "Complete"
        elif attempted or active.get(case):
            status = f"{validated_count}/5 validated"
            failures = {"build failed" if row["text_bytes"] is None else "workload failed"
                        for row in attempted.values() if not row["validated"]}
            if failures:
                status += ", " + ", ".join(sorted(failures))
            if active.get(case):
                status += ", running " + ", ".join(sorted(active[case]))
        else:
            status = "Pending"
        report += f"| {position} | {case} | {status} |\n"
    report += """
[Plot](spec2026-search-variants.png) · [Raw SPEC records](spec2026-search-variants-results.jsonl) · [Archived comparison](spec2026-hybrid-results.jsonl)
"""
    REPORT.write_text(report)
    print(row(f"Total ({count})", totals).strip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path)
    parser.add_argument("--plot-data", type=Path, required=True)
    args = parser.parse_args()

    records = {(row["benchmark"], row["variant"]): row for row in read(DATA)}
    cases = list(dict.fromkeys(case for case, _ in records))
    pending = {}
    attempts = {}
    active = {}
    for row in read(args.snapshot):
        if row.get("active"):
            active.setdefault(row["benchmark"], set()).add(row["variant"])
            continue
        attempts.setdefault(row["benchmark"], {})[row["variant"]] = row
        if row["validated"]:
            validate(row)
            pending.setdefault(row["benchmark"], {})[row["variant"]] = row
    queue = runpy.run_path(str(ROOT / "run-spec2026-remaining.py"))["QUEUE"]
    for case in queue:
        rows = pending.get(case, {})
        combined = {column for column in COLUMNS if (case, column) in records} | set(rows)
        if all(column in combined for column in COLUMNS):
            if case not in cases:
                cases.append(case)
            records.update({(case, variant): row for variant, row in rows.items()})
    cases = ordered_cases(cases, queue)
    data = comparison(records, cases)
    args.plot_data.write_text(json.dumps(data))
    DATA.write_text("".join(json.dumps(row, sort_keys=True) + "\n" for row in records.values()))
    write_report(records, cases, data, queue, attempts, active)


if __name__ == "__main__":
    main()
