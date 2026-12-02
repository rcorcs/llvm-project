"""Compare the two MergeReg-only ABC links with the archived comparator."""

import argparse
import json
from pathlib import Path


STOCK = 5_898_332
ARCHIVED = 5_807_524
PHASES = ("whole-functions", "branches")


def read_arm(path, name):
    rows = [json.loads(line) for line in path.read_text().splitlines()]
    if len(rows) != 1:
        raise ValueError(f"{name} requires one finished SPEC result")
    row = rows[0]
    if (
        row["benchmark"] != "729.abc_r"
        or row["profile"] != "mergereg"
        or not row["validated"]
        or len(row["lto"]) != 1
    ):
        raise ValueError(f"{name} has no validated single-pass ABC result")
    trial = row["lto"][0]
    if trial.get("search", "current") != name or trial.get("pass", "mergereg") != "mergereg":
        raise ValueError(f"unexpected pass or search in {name}")
    if tuple(phase["phase"] for phase in trial["phases"]) != PHASES:
        raise ValueError(f"unexpected search phase in {name}")
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("current", type=Path)
    parser.add_argument("reference", type=Path)
    args = parser.parse_args()
    arms = [read_arm(path, name) for path, name in
            ((args.current, "current"), (args.reference, "reference"))]

    print("| ABC Full LTO profile | Linked text (bytes) | Saved vs. stock | Above HyFM+HyBF | Whole merges | Branch merges | Build seconds |")
    print("| --- | ---: | ---: | ---: | ---: | ---: | ---: |")
    print(f"| Archived stock | {STOCK:,} | 0 | {STOCK - ARCHIVED:+,} | | | |")
    print(f"| Archived HyFM+HyBF | {ARCHIVED:,} | {STOCK - ARCHIVED:,} | 0 | | | |")
    for name, row in zip(("Current search", "Reference search"), arms):
        size = row["text_bytes"]
        whole, branch = (phase["merges"] for phase in row["lto"][0]["phases"])
        print(f"| {name} | {size:,} | {STOCK - size:,} | {size - ARCHIVED:+,} | {whole:,} | {branch:,} | {row['build_seconds']:,.1f} |")


if __name__ == "__main__":
    main()
