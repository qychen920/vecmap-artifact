#!/usr/bin/env python3
"""Put measured results into the data of the measured figures.

ae/run.sh does this after every run, through ae/collect.py. To do it again for
all finished runs of one or more results directories; the last run of a point
counts:

    python3 ae/figure_data.py RESULTS_DIR...

The data is in figures/measured/data. It has the rows of the paper's data in
figures/src/data; a value that was not measured is empty.
"""
import csv
import json
import os
import sys
from pathlib import Path

import collect

ROOT = Path(__file__).resolve().parent.parent
PAPER = ROOT / "figures/src/data"
DATA = ROOT / "figures/measured/data"
FILES = {"graph-rw": "figure11.csv", "M-Interp": "figure11.csv",
         "graph-db": "figure12.csv", "embed-lookup": "figure12.csv", "client-threads": "figure13.csv"}


def number(value):
    return "" if value is None else f"{value:.6f}"


def rewrite(path, change):
    """Replace the rows of a CSV file by change(rows), all or nothing."""
    with open(path, newline="") as handle:
        reader = csv.DictReader(handle)
        rows, columns = list(reader), reader.fieldnames
    rows = change(rows)
    temporary = path.with_name(path.name + ".tmp")
    with open(temporary, "w", newline="") as handle:
        writer = csv.DictWriter(handle, columns, lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    os.chmod(temporary, path.stat().st_mode & 0o777)
    os.replace(temporary, path)


def create(data):
    """Start with the rows of the paper's data, without its values."""
    data.mkdir(parents=True, exist_ok=True)
    for paper in PAPER.glob("*.csv"):
        if (data / paper.name).exists():
            continue
        with open(paper, newline="") as handle:
            reader = csv.DictReader(handle)
            rows, columns = list(reader), reader.fieldnames
        if "metric" in columns:
            rows = [{key: row[key] for key in ("workload", "point", "metric")} for row in rows]
        else:  # Figure 14: a run adds its rows
            rows = []
        with open(data / paper.name, "w", newline="") as handle:
            writer = csv.DictWriter(handle, columns, restval="", lineterminator="\n")
            writer.writeheader()
            writer.writerows(rows)


def latencies(run_dir, workload):
    """(average, 99th percentile) in seconds."""
    if workload == "embed-lookup":
        report = collect.qdrant_report(run_dir / "client.stdout.log")["latency_sec"]
        return report["avg"], report["p99"]
    report = json.loads((run_dir / "client/LDBC-SNB-results.json").read_text())
    [query] = report["all_metrics"]
    if query["unit"] != "MICROSECONDS":
        collect.fail(f"unexpected unit {query['unit']} in the LDBC result")
    return query["run_time"]["mean"] / 1e6, query["run_time"]["99th_percentile"] / 1e6


def update_bars(run_dir, result, data):
    """Figures 11 to 13: set the column of the system in the rows of the point."""
    workload, system = result["workload"], result["system"]
    iops = result["steady_read_iops"]
    values = {"disk_kiops": None if iops is None else iops / 1000}
    if workload in ("graph-rw", "M-Interp"):
        values["exec_time_s"] = result["value"]
    else:
        values["qps"] = result["value"]
        values["avg_latency_s"], values["p99_latency_s"] = latencies(run_dir, workload)

    def change(rows):
        for row in rows:
            if row["workload"] == workload and row["point"] == result["point"]:
                row[system] = number(values.pop(row["metric"]))
        if values:
            collect.fail(f"{FILES[workload]} has no row for {workload} {result['point']} {', '.join(values)}")
        return rows

    rewrite(data / FILES[workload], change)
    return FILES[workload]


def update_policy(run_dir, result, data):
    """Figure 14: replace the rows of the system and policy."""
    summary, timeline = [], []
    for phase, log, qps in (("cold", "phase1", result["value"]), ("warm", "phase2", result["phase2_value"])):
        key = {"system": result["system"], "policy": result["point"], "phase": phase}
        seconds = collect.qdrant_report(run_dir / f"{log}.stdout.log")["duration_sec_actual"]
        summary.append({**key, "exec_time_s": number(seconds), "qps": number(qps)})
        with open(run_dir / f"{log}.qps.csv") as handle:
            rows = csv.DictReader(line for line in handle if not line.startswith("#"))
            done = [int(row["completed_total"]) for row in rows]
        timeline += [{**key, "second": second, "qps": after - before}
                     for second, (before, after) in enumerate(zip(done, done[1:]))]

    def replace(new):
        def change(rows):
            return [row for row in rows
                    if (row["system"], row["policy"]) != (result["system"], result["point"])] + new
        return change

    rewrite(data / "figure14-summary.csv", replace(summary))
    rewrite(data / "figure14-timeline.csv", replace(timeline))
    return "figure14-summary.csv, figure14-timeline.csv"


def update(run_dir, data):
    result = json.loads((run_dir / "result.json").read_text())
    change = update_policy if result["workload"] == "adaptive-policy" else update_bars
    try:
        create(data)
        files = change(run_dir, result, data)
    except PermissionError as error:
        print(f"[ae] WARNING: the data of the figures was not updated: {error}")
        return
    print(f"[ae] updated in {data}: {files}")


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    runs = [path.parent for results in map(Path, sys.argv[1:]) for system in ("mmap", "mmap-fl", "vecmap")
            for path in results.glob(f"{system}/*/*/result.json")]
    if not runs:
        sys.exit(f"error: no finished runs under {' '.join(sys.argv[1:])}")
    for run_dir in sorted(runs, key=lambda run: (run / "result.json").stat().st_mtime):
        update(run_dir, DATA)


if __name__ == "__main__":
    main()
