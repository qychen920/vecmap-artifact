#!/usr/bin/env python3
"""Turn the raw files of one run directory into result.json.

    collect.py RUN_DIR [FIGURE_DATA]

With FIGURE_DATA, also put the result into the data of the measured figures.
"""
import csv
import json
import re
import struct
import sys
from pathlib import Path

BASE = {"client-threads": "graph-db", "adaptive-policy": "embed-lookup"}


def fail(message):
    sys.exit(f"error: {message}")


def json_objects(text):
    decoder = json.JSONDecoder()
    position = text.find("{")
    while position >= 0:
        try:
            value, end = decoder.raw_decode(text, position)
            yield value
        except json.JSONDecodeError:
            end = position + 1
        position = text.find("{", end)


def qdrant_report(log):
    reports = [r for r in json_objects(log.read_text(errors="replace")) if "client_model" in r]
    if not reports:
        fail(f"the Qdrant client printed no result in {log.name}; see its stderr.log")
    return reports[-1]


def qdrant_qps(log, queries):
    report = qdrant_report(log)
    if report["queries_failed"] or report["queries_measured"] != queries:
        fail(f"{report['queries_measured']} of {queries} queries succeeded")
    return float(report["qps"])


def performance(run_dir, meta):
    """(value, unit) of the metric that the paper reports for the workload."""
    workload = BASE.get(meta["workload"], meta["workload"])
    if workload == "graph-rw":
        found = re.findall(r"total time\s+([\d.]+)s", (run_dir / "stdout.log").read_text(errors="replace"))
        if len(found) != 1:
            fail("KnightKing did not print its total time; see stdout.log")
        return float(found[0]), "s"
    if workload == "M-Interp":
        return float(meta["end_epoch"]) - float(meta["start_epoch"]), "s"
    if workload == "graph-db":
        path = run_dir / "client" / "LDBC-SNB-results.json"
        if not path.exists():
            fail("the LDBC client wrote no result; see client.stderr.log")
        report = json.loads(path.read_text())
        if int(report["total_count"]) != int(meta["queries"]):
            fail(f"{report['total_count']} of {meta['queries']} queries finished")
        return float(report["throughput"]), "queries/s"
    if workload == "embed-lookup":
        log = "phase1.stdout.log" if meta["workload"] == "adaptive-policy" else "client.stdout.log"
        return qdrant_qps(run_dir / log, int(meta["queries"])), "queries/s"
    fail(f"unknown workload {workload}")


def steady_iops(run_dir, meta):
    """Mean read IOPS from when memory is 95 % full to the end of the workload."""
    if meta["memory_high"] == "none":
        return None
    start, end = float(meta["start_epoch"]), float(meta["end_epoch"])
    with open(run_dir / "samples.csv") as handle:
        rows = [row for row in csv.DictReader(line for line in handle if not line.startswith("#"))
                if row["reads_completed"] and start <= float(row["epoch"]) <= end]
    limit = int(meta["memory_high"])
    full = next((i for i, row in enumerate(rows) if int(row["memory_current"]) >= 0.95 * limit), None)
    if full is None or len(rows) - full < 2:
        return None
    first, last = rows[full], rows[-1]
    seconds = float(last["epoch"]) - float(first["epoch"])
    return (int(last["reads_completed"]) - int(first["reads_completed"])) / seconds


def vmap_statistics(run_dir):
    """Counters of the user library, summed over threads; see vmap.h."""
    data = (run_dir / "vmap.stats").read_bytes()
    names = ("calls", "lanes", "skipped", "lookups", "batches", "pages")
    totals = [sum(column) for column in zip(*struct.iter_unpack("<8Q", data))]
    statistics = dict(zip(names, totals))
    if not statistics["calls"] or not statistics["batches"]:
        fail(f"the inserted vector page faults did not run: {statistics}")
    return statistics


def main():
    run_dir = Path(sys.argv[1])
    meta = dict(line.split("=", 1) for line in (run_dir / "run_meta.txt").read_text().splitlines() if "=" in line)
    value, unit = performance(run_dir, meta)
    iops = steady_iops(run_dir, meta)
    result = {key: meta[key] for key in ("system", "workload", "point", "kernel")}
    result.update(value=value, unit=unit, steady_read_iops=iops)
    if meta["workload"] == "adaptive-policy":
        result["phase2_value"] = qdrant_qps(run_dir / "phase2.stdout.log", int(meta["queries"]))
    if meta["system"] == "vecmap":
        result["vmap"] = vmap_statistics(run_dir)
    (run_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    line = f"[ae] result: {value:.2f} {unit}"
    if "phase2_value" in result:
        line += f" (cold), {result['phase2_value']:.2f} {unit} (warm)"
    else:
        line += ", read IOPS " + ("not measured (memory never filled)" if iops is None else f"{iops / 1000:.0f}K")
    print(line)
    if len(sys.argv) > 2:
        import figure_data
        figure_data.update(run_dir, Path(sys.argv[2]))


if __name__ == "__main__":
    main()
