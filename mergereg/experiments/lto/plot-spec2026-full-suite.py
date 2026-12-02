"""Plot validated stock, MergeReg, and HyFM+HyBF Full LTO measurements."""

import argparse
from html import escape
import json
import math
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


SERIES = (("reference", "Reference", "#a66313"),
          ("reference-general", "Reference + general", "#007968"),
          ("hyfm-general", "HyFM search + general", "#4861b6"),
          ("general", "General alone", "#a64c7c"),
          ("hyfm-hybf", "HyFM+HyBF", "#667389"))
PHASES = {
    "reference": ("reference", ["whole-functions", "branches"]),
    "reference-general": ("reference", ["whole-functions", "branches", "any-region"]),
    "hyfm-general": ("hyfm", ["whole-functions", "any-region"]),
    "general": ("current", ["any-region"]),
}


def load_results(path):
    results = {}
    for line in path.read_text().splitlines():
        row = json.loads(line)
        if not row["validated"]:
            continue
        variant = row["variant"]
        links = row["lto"]
        if row["size"] != "test" or min(row["text_bytes"], row["build_seconds"]) <= 0:
            raise ValueError(f"invalid validated measurement for {row['benchmark']}")
        if variant in PHASES:
            search, phases = PHASES[variant]
            if not links or len(links) != len(row["binaries"]) or not all(
                link["search"] == search
                and [phase["phase"] for phase in link["phases"]] == phases
                and link["align_complete_blocks"]
                and link["tti_region_margin_percent"] == 60
                and link["tti_phi_margin_edge_threshold"] == 0
                and link["tti_weights"] == {"phi_edge": 3, "select": 0, "thunk": 10, "argument": 5}
                and link["size_gate"] == "tti"
                and link["object_trials"] == link["full_clones"] == 0
                for link in links
            ):
                raise ValueError(f"unexpected MergeReg configuration for {row['benchmark']}")
        results[row["benchmark"], variant] = row
    return results


def chart(results, queue, timing):
    metric = "build_seconds" if timing else "text_bytes"
    ratios = {}
    for case in queue:
        stock = results.get((case, "stock"))
        if stock is None:
            continue
        rates = {
            variant: results[case, variant][metric] / stock[metric]
            for variant, _, _ in SERIES if (case, variant) in results
        }
        if rates:
            ratios[case] = rates

    counts = [sum(variant in row for row in ratios.values()) for variant, _, _ in SERIES]
    matched = [row for case, row in ratios.items()
               if ".specrand_" not in case and len(row) == len(SERIES)]
    if matched:
        ratios[f"Geomean ({len(matched)} matched)"] = {
            variant: math.exp(sum(math.log(row[variant]) for row in matched) / len(matched))
            for variant, _, _ in SERIES
        }
    transform = math.log2 if timing else lambda ratio: 100 * (1 - ratio)
    values = [transform(value) for row in ratios.values() for value in row.values()]
    if timing:
        low = min(0, math.floor(min(values, default=0)))
        high = max(1, math.ceil(max(values, default=0)))
        step = max(1, math.ceil((high - low) / 9))
    else:
        step = max(1, math.ceil((max([0, *values]) - min([0, *values])) / 7))
        low = math.floor(min([0, *values]) / step)
        high = max(1, math.ceil(max([0, *values]) / step))
        low, high = low * step, high * step
    width, left, right = 1080, 215, 975
    top, row_height = 185, 18 * len(SERIES) + 10
    height = top + max(1, len(ratios)) * row_height + 106
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}">',
           f'<rect width="{width}" height="{height}" fill="#fff"/>']
    axis_low = low - 0.09 * (high - low) if low < 0 else low

    def x(value):
        return left + (value - axis_low) / (high - axis_low) * (right - left)

    def label(px, y, value, size=15, color="#18283c", anchor="start", bold=False):
        out.append(f'<text x="{px}" y="{y}" text-anchor="{anchor}" fill="{color}" '
                   f'font-family="Arial,sans-serif" font-size="{size}" '
                   f'font-weight="{700 if bold else 400}">{escape(value)}</text>')

    def rect(px, y, width, height, color):
        out.append(f'<rect x="{px}" y="{y}" width="{width}" height="{height}" fill="{color}"/>')

    title = "Compilation time increase" if timing else "Linked code-size reduction"
    subtitle = "Wall-clock build time relative to stock (log scale)" if timing else "Linked .text reduction relative to stock"
    label(34, 46, f"{title} on SPEC CPU 2026", 29, bold=True)
    label(34, 75, f"{subtitle} · LLVM 23.1.6 · AArch64 Full LTO", 17)
    for i, ((_, name, color), count) in enumerate(zip(SERIES, counts)):
        px, py = 34 + 338 * (i % 3), 100 + 26 * (i // 3)
        rect(px, py, 15, 15, color)
        label(px + 23, py + 13, f"{name} · {count}/{len(queue)}")

    bottom = top + max(1, len(ratios)) * row_height
    ticks = sorted({0, high, *range(low, high + 1, step)})
    for tick in ticks:
        rect(x(tick), top - 6, 1.5 if tick == 0 else 1, bottom - top + 6,
             "#77889f" if tick == 0 else "#dbe3ee")
        label(x(tick), bottom + 22, f"{2 ** tick:g}×" if timing else f"{tick:d}%",
              14, "#40536d", "middle")
    if not ratios:
        label(34, top + 22, "Waiting for validated comparisons.")
    for i, (case, values_by_variant) in enumerate(ratios.items()):
        y = top + i * row_height
        label(left - 12, y + row_height // 2, case, 14, anchor="end",
              bold=case.startswith("Geomean"))
        for j, (variant, _, color) in enumerate(SERIES):
            if variant not in values_by_variant:
                continue
            ratio = values_by_variant[variant]
            value = transform(ratio)
            start, end = x(0), x(value)
            rect(min(start, end), y + 16*j, max(abs(end - start), 1.5), 12, color)
            prefer_right = value >= 0
            label(end + 5 if prefer_right else end - 5, y + 16*j + 10,
                  f"{ratio:.2f}×" if timing else f"{value:.2f}%",
                  12, color, "start" if prefer_right else "end")
    label(34, bottom + 52, "MergeReg uses complete-block alignment where applicable and a 60% TTI region margin.", 14)
    label(34, bottom + 76,
          "Validated SPEC test runs only. The geomean uses entries with all five comparisons and excludes specrand.", 14, "#40536d")
    out.append("</svg>")
    return "\n".join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path)
    parser.add_argument("queue", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    results = load_results(args.results)
    queue = args.queue.read_text().splitlines()
    args.output.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=args.output) as directory:
        scratch = Path(directory)
        for timing, suffix in ((False, "code-size"), (True, "build-time")):
            svg, png = scratch / "chart.svg", scratch / "chart.png"
            svg.write_text(chart(results, queue, timing))
            subprocess.run(["rsvg-convert", "-z", "2", "-o", str(png), str(svg)], check=True)
            png.replace(args.output / f"spec2026-full-suite-{suffix}.png")


if __name__ == "__main__":
    main()
