"""Extract whole-function triplets and quartets from the ABC archive audit."""

import argparse
import json
from pathlib import Path


def load_groups(archive):
    pairs = {
        row["helper"]: row
        for line in archive.read_text().splitlines()
        if (row := json.loads(line))["kind"] == "hyfm-pair"
    }
    consumed = {name for row in pairs.values() for name in row["archive_inputs"]}

    def leaves(name):
        if name not in pairs:
            return [name]
        row = pairs[name]
        return leaves(row["left"]) + leaves(row["right"])

    groups = []
    for helper, row in pairs.items():
        if helper in consumed:
            continue
        functions = leaves(helper)
        if len(functions) in (3, 4):
            groups.append({"id": row["id"], "functions": functions})
    return groups


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    args = parser.parse_args()
    print(json.dumps(load_groups(args.archive), indent=2))


if __name__ == "__main__":
    main()
