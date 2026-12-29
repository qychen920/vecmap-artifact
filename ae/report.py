#!/usr/bin/env python3
"""Compare the results of ae/run.sh with the numbers of the paper's Figures 11 to 14.

Writes summary.md, summary.csv and one chart per workload to the output
directory. The paper's values are in ae/paper-results.csv.
"""
import argparse
import csv
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAPER = ROOT / "ae/paper-results.csv"
SYSTEMS = ["mmap", "mmap-fl", "vecmap"]
LABELS = {"mmap": "mmap", "mmap-fl": "mmap + FL", "vecmap": "VecMap"}
COLORS = {"mmap": "#8c8c8c", "mmap-fl": "#4c86c6", "vecmap": "#d1662b"}
RATIOS = ["12.5", "25", "50", "75"]
THREADS = ["22", "44", "88", "176", "352"]
# workload -> (title, unit, lower is better, points, name of the points)
WORKLOADS = {
    "graph-rw": ("Figure 11: Graph-RW (KnightKing)", "s", True, RATIOS, "In-memory ratio, %"),
    "M-Interp": ("Figure 11: M-Interp", "s", True, RATIOS, "In-memory ratio, %"),
    "graph-db": ("Figure 12: Graph-DB (LiveGraph, Q3)", "queries/s", False, RATIOS, "In-memory ratio, %"),
    "embed-lookup": ("Figure 12: Embed-Lookup (Qdrant)", "queries/s", False, RATIOS, "In-memory ratio, %"),
    "client-threads": ("Figure 13: LiveGraph client threads", "queries/s", False, THREADS, "Client threads"),
}
# Figure 14: (system, policy) -> label
POLICIES = {
    ("mmap-fl", "none"): "mmap + FL",
    ("vecmap", "always"): "VecMap, always vectorize",
    ("vecmap", "adaptive"): "VecMap, adaptive",
}


def paper_values(workload):
    with open(PAPER, newline="") as handle:
        return {(row["system"], row["point"]): float(row["value"])
                for row in csv.DictReader(handle) if row["workload"] == workload}


def result(results, system, workload, point):
    path = results / system / workload / point / "result.json"
    return json.loads(path.read_text()) if path.exists() else {}


def faster(values, system, base, point, lower_is_better):
    """How many times faster system is than base; None if a run is missing."""
    ours, other = values.get((system, point)), values.get((base, point))
    if not ours or not other:
        return None
    return other / ours if lower_is_better else ours / other


def shown(value, suffix=""):
    return "-" if value is None else f"{value:.2f}{suffix}"


def thousands(value):
    return "-" if value is None else f"{value / 1000:.0f}K"


def save_chart(path, title, unit, xlabel, points, series):
    """series: panel name -> [(label, color, values by point)]"""
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    figure, axes = plt.subplots(1, len(series), figsize=(9, 3.2), sharey=True)
    for axis, (name, bars) in zip(axes, series.items()):
        width = 0.8 / len(bars)
        for i, (label, color, values) in enumerate(bars):
            axis.bar([x + (i - (len(bars) - 1) / 2) * width for x in range(len(points))],
                     [values.get(point) or 0 for point in points], width=width * 0.95, color=color, label=label)
        axis.set_xticks(range(len(points)), points)
        axis.set_xlabel(xlabel)
        axis.set_title(name)
    axes[0].set_ylabel(unit)
    axes[-1].legend(frameon=False, fontsize=7)
    figure.suptitle(title)
    figure.tight_layout()
    path.parent.mkdir(parents=True, exist_ok=True)
    figure.savefig(path)
    plt.close(figure)


def compare(args, workload, rows):
    """Tables for one workload of Figures 11 to 13."""
    title, unit, lower, points, axis_name = WORKLOADS[workload]
    results = {(s, p): result(args.results, s, workload, p) for s in SYSTEMS for p in points}
    measured = {key: value["value"] for key, value in results.items() if value}
    if not measured:
        return []
    paper = paper_values(workload)
    lines = [f"## {title}, {unit}, {'lower' if lower else 'higher'} is better", "",
             f"| {axis_name} | System | Paper | Measured | Paper speedup over mmap | Measured speedup over mmap | Measured read IOPS |",
             "|---|---|---|---|---|---|---|"]
    for point in points:
        for system in SYSTEMS:
            speedups = [faster(values, system, "mmap", point, lower) for values in (paper, measured)]
            ours, published = measured.get((system, point)), paper.get((system, point))
            iops = results[system, point].get("steady_read_iops")
            lines.append(f"| {point} | {LABELS[system]} | {shown(published)} | {shown(ours)} "
                         f"| {shown(speedups[0], 'x')} | {shown(speedups[1], 'x')} | {thousands(iops)} |")
            rows.append([workload, point, system, unit, published, ours, *speedups, iops])
    if not args.no_charts:
        def bars(values):
            return [(LABELS[s], COLORS[s], {p: values.get((s, p)) for p in points}) for s in SYSTEMS]
        save_chart(args.out / f"{workload}.pdf", title, unit, axis_name, points,
                   {"Paper": bars(paper), "This machine": bars(measured)})
    return lines + [""]


def compare_policies(args, rows):
    """Figure 14."""
    measured = {key: result(args.results, key[0], "adaptive-policy", key[1]) for key in POLICIES}
    if not any(measured.values()):
        return []
    paper = paper_values("adaptive-policy")
    title = "Figure 14: Qdrant adaptive policy, no memory limit"
    lines = [f"## {title}, queries/s, higher is better", "",
             "| System | Paper, cold | Measured, cold | Paper, warm | Measured, warm |", "|---|---|---|---|---|"]
    for key, label in POLICIES.items():
        published = [paper.get((key[0], f"{key[1]}, {phase}")) for phase in ("cold", "warm")]
        ours = [measured[key].get(field) for field in ("value", "phase2_value")]
        lines.append(f"| {label} | {shown(published[0])} | {shown(ours[0])} | {shown(published[1])} | {shown(ours[1])} |")
        for phase, value, own in zip(("cold", "warm"), published, ours):
            rows.append(["adaptive-policy", f"{key[1]}, {phase}", key[0], "queries/s", value, own, None, None, None])
    if not args.no_charts:
        colors = ["#4c86c6", "#8c8c8c", "#d1662b"]
        phases = ["cold", "warm"]
        published = [(label, color, {p: paper.get((key[0], f"{key[1]}, {p}")) for p in phases})
                     for (key, label), color in zip(POLICIES.items(), colors)]
        ours = [(label, color, {"cold": measured[key].get("value"), "warm": measured[key].get("phase2_value")})
                for (key, label), color in zip(POLICIES.items(), colors)]
        save_chart(args.out / "adaptive-policy.pdf", title, "queries/s", "Page cache", phases,
                   {"Paper": published, "This machine": ours})
    return lines + [""]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--results", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--no-charts", action="store_true", help="tables only; needs no matplotlib")
    args = parser.parse_args()

    lines, rows = ["# Results compared with the paper", ""], []
    for workload in WORKLOADS:
        lines += compare(args, workload, rows)
    lines += compare_policies(args, rows)
    if not rows:
        sys.exit(f"error: no finished runs under {args.results}; start with ae/run.sh")

    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / "summary.md").write_text("\n".join(lines))
    with open(args.out / "summary.csv", "w", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(["workload", "point", "system", "unit", "paper", "measured",
                         "paper_speedup", "measured_speedup", "measured_read_iops"])
        writer.writerows(rows)
    print("\n".join(lines))
    print(f"Written to {args.out}")


if __name__ == "__main__":
    main()
