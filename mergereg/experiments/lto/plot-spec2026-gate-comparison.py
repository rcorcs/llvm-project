"""Compare archived native-gate SPEC runs with fresh TTI-gate runs."""

import argparse
from html import escape
import math
from pathlib import Path
import runpy
import subprocess
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parent
SERIES = (("HyFM+HyBF", "#71829a"), ("Reference", "#b57a19"),
          ("Reference + general", "#007773"), ("HyFM search + general", "#4760bf"))


def matched_runs(snapshot, margin=None, current_only=False):
    source = runpy.run_path(str(ROOT / "update-spec2026-results.py"))
    read, columns = source["read"], source["COLUMNS"]
    earlier = {(row["benchmark"], row["variant"]): row for row in read(source["DATA"])}
    fallback = {(row["benchmark"], row["profile"]): row for row in read(source["ARCHIVE"])
                if row["validated"] and row["size"] == "test"}
    fresh = {(row["benchmark"], row["variant"]): row for row in read(snapshot)}
    queue = runpy.run_path(str(ROOT / "run-spec2026-remaining.py"))["QUEUE"]
    cases = list(dict.fromkeys(case for case, _ in earlier))
    if current_only:
        cases = list(dict.fromkeys(cases + [case for case, _ in fresh]))
    cases = source["ordered_cases"](cases, queue)
    for case in cases:
        current = [fresh.get((case, column)) for column in columns]
        if not all(row and row["validated"] for row in current):
            continue
        for row in current:
            source["validate"](row)
            if row["profile"] == "mergereg":
                if not all(link["size_gate"] == "tti" and link["object_trials"] == 0
                           and link["full_clones"] == 0 for link in row["lto"]):
                    raise ValueError(f"unexpected profitability gate for {case}")
                if any(link.get("tti_region_margin_percent") != margin for link in row["lto"]):
                    raise ValueError(f"unexpected TTI region margin for {case}")
        old_profiles = {"stock": "baseline", "hyfm-hybf": "hyfm-hybf"}
        old = None if current_only else [earlier.get((case, column)) or fallback[case, old_profiles[column]]
                                        for column in columns]
        yield source["LABELS"][case], old, current


def chart(runs, metric, current_title, current_only=False):
    timing = metric == "build_seconds"
    count = len(runs)
    width = max(1250, (count + 2) * 230 + 135)
    height = 725 if current_only else 1210
    left, right = 103, width - 36
    group_width = (right - left) / (count + 2)
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}">',
           f'<rect width="{width}" height="{height}" fill="white"/>']

    def label(x, y, value, size=16, weight=400, anchor="start", color="#18283c"):
        out.append(f'<text x="{x}" y="{y}" fill="{color}" font-family="Arial, sans-serif" '
                   f'font-size="{size}" font-weight="{weight}" text-anchor="{anchor}">{escape(value)}</text>')

    def rect(x, y, w, h, color):
        out.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" fill="{color}"/>')

    panels = []
    for index in ((2,) if current_only else (1, 2)):
        rows = [[row[metric] for row in entry[index]] for entry in runs]
        pooled = [sum(column) for column in zip(*rows)]
        geomean = [math.exp(sum(math.log(row[i] / row[0]) for row in rows) / count)
                   for i in range(len(rows[0]))]
        rows.extend((pooled, geomean))
        panels.append(rows)

    def relative(row):
        return [part / row[0] if timing else 100 * (1 - part / row[0]) for part in row[1:]]

    values = [value for rows in panels for row in rows for value in relative(row)]
    if timing:
        baseline = 1
        low, high = min(0.8, min(values) * 0.81), max(2, max(values) * 1.35)
        ticks = [m * 10 ** e for e in range(math.floor(math.log10(low)), math.ceil(math.log10(high)))
                 for m in (1, 2, 5) if low <= m * 10 ** e <= high]
        scale = math.log
    else:
        baseline = 0
        span = max(0.12, max(0, max(values)) - min(0, min(values)))
        magnitude = 10 ** math.floor(math.log10(span / 6))
        step = next(m * magnitude for m in (1, 2, 2.5, 5, 10) if m * magnitude >= span / 6)
        first = math.floor(min(0, min(values)) / step - 0.12)
        last = math.ceil(max(0, max(values)) / step + 0.12)
        low, high = first * step, last * step
        ticks = [i * step for i in range(first, last + 1)]
        scale = float

    def fmt(value, tick=False):
        if timing:
            return f"{value:g}×" if tick else f"{value:.{2 if value < 10 else 1}f}×"
        return f"{value:g}%" if tick else f"{value:.2f}%".replace("-", "−")

    label(left, 49, "Compilation time on SPEC CPU 2026" if timing else "Linked code size on SPEC CPU 2026", 32, 700)
    units = "Wall-clock build time · logarithmic scale" if timing else "Linked .text savings · negative values indicate growth"
    cohort = "program" if count == 1 else "programs"
    label(left, 80, f"{units} · {count} matched {cohort}", 19)
    for x, (name, color) in zip((left, 275, 460, 670), SERIES):
        rect(x, 100, 17, 17, color)
        label(x + 26, 114, name)

    names = [name for name, *_ in runs] + ["Pooled total", "Geomean"]
    titles = (current_title,) if current_only else ("Archived native gate", current_title)
    for index, (title, rows) in enumerate(zip(titles, panels)):
        top, bottom = 175 + index * 485, 562 + index * 485

        def y(value):
            return bottom - (scale(value) - scale(low)) / (scale(high) - scale(low)) * (bottom - top)

        label(left, top - 15, title, 20, 700)
        rect(right - 2 * group_width + 6, top, 2 * group_width - 6, bottom - top, "#f1f5fa")
        for tick in ticks:
            ty = y(tick)
            rect(left, ty, right - left, 1.5 if tick == baseline else 1,
                 "#8190a5" if tick == baseline else "#dce4ee")
            label(left - 10, ty + 5, fmt(tick, tick=True), 14, anchor="end")
        for group, (name, row) in enumerate(zip(names, rows)):
            center = left + (group + 0.5) * group_width
            for i, (value, (_, color)) in enumerate(zip(relative(row), SERIES)):
                x, end = center + (i - 1.5) * 50, y(value)
                rect(x - 17, min(y(baseline), end), 34, max(1.5, abs(y(baseline) - end)), color)
                label(x, end - 7 if value >= baseline else end + 14, fmt(value), 13, anchor="middle")
            label(center, bottom + 46, name, 17, 700, "middle")
            if name == "Geomean":
                stock = "Equal weight per program"
            else:
                stock = f"{row[0]:.1f} s stock" if timing else f"{row[0]:,} stock bytes"
            label(center, bottom + 69, stock, 14, anchor="middle", color="#465971")

    label(left, height - 49, "Each panel uses its own stock Full LTO baseline. The geometric mean uses per-program ratios, and pooled totals use summed measurements.", 16)
    reused_controls = any(row.get("reused_from") for _, _, current in runs for row in current[:2])
    if timing and current_only:
        note = "Builds can overlap across benchmark queues. Some stock and HyFM+HyBF controls are reused."
    elif timing:
        note = ("Archived builds came from several sessions. The rerun reuses some stock and HyFM+HyBF controls."
                if reused_controls else "Archived builds came from several sessions. New builds run one configuration at a time.")
    elif current_only:
        note = "Programs enter the plot after all five configurations pass the SPEC test workload."
    else:
        note = "Only programs with five validated configurations in both cohorts are shown."
    label(left, height - 21, note, 16)
    out.append("</svg>")
    return "\n".join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path)
    parser.add_argument("output_dir", type=Path)
    parser.add_argument("--tuned-margin", type=int)
    parser.add_argument("--current-only", action="store_true",
                        help="Include fresh programs without an archived native-gate comparison")
    args = parser.parse_args()
    runs = list(matched_runs(args.snapshot, args.tuned_margin, args.current_only))
    if not runs:
        print(0)
        return
    tuned = args.tuned_margin is not None
    current_title = f"Tuned TTI gate · {args.tuned_margin}% region margin" if tuned else "New TTI gate"
    prefix = "spec2026-tti-expanded" if args.current_only else "spec2026-tti-tuned" if tuned else "spec2026-tti"
    with TemporaryDirectory(dir=args.output_dir) as temporary:
        root = Path(temporary)
        for metric, suffix in (("text_bytes", "code-size"), ("build_seconds", "build-time")):
            svg, png = root / "figure.svg", root / "figure.png"
            svg.write_text(chart(runs, metric, current_title, args.current_only))
            subprocess.run(["rsvg-convert", "-z", "2", "-o", str(png), str(svg)], check=True)
            png.replace(args.output_dir / f"{prefix}-{suffix}.png")
    print(len(runs))


if __name__ == "__main__":
    main()
