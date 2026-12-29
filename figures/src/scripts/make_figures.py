#!/usr/bin/env python3
"""Draw Figures 11 to 14 of the VecMap paper from measured values only.

ae/run.sh writes the values to figures/measured/data. Each figure becomes one
file, figures/measured/Figure <number>-<title>.pdf, with the number and the
title of the paper. A value that was not measured is left out.
"""
import argparse
import sys
from pathlib import Path

import common
import figure11
import figure12
import figure13
import figure14

FIGURES = {11: figure11, 12: figure12, 13: figure13, 14: figure14}
MEASURED = common.SRC.parent / "measured"


def count(number, data):
    """(measured, all) values of the main metric of a figure."""
    if number == 14:
        lines = [(system, policy) for (system, policy), *_ in figure14.LINES]
        found = {(row["system"], row["policy"], row["phase"]) for row in common.read_csv(data / "figure14-summary.csv")}
        return len(found), 2 * len(lines)
    values = [row[system] for row in common.read_csv(data / f"figure{number}.csv")
              if row["metric"] in ("exec_time_s", "qps") for system in common.SYSTEMS]
    return sum(value != "" for value in values), len(values)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--data", type=Path, default=MEASURED / "data")
    parser.add_argument("--output", type=Path, default=MEASURED)
    parser.add_argument("--only", type=int, nargs="*", choices=FIGURES, default=list(FIGURES), metavar="NUMBER")
    args = parser.parse_args()

    if not (args.data / "figure11.csv").exists():
        sys.exit(f"error: nothing measured yet in {args.data}; start with ae/run.sh")
    args.output.mkdir(parents=True, exist_ok=True)
    for number in args.only:
        figure = FIGURES[number]
        path = args.output / f"Figure {number}-{figure.TITLE}.pdf"
        measured, total = count(number, args.data)
        if measured:
            figure.draw(args.data, path)
            print(f"{path}: {measured} of {total} values measured")
        else:
            path.unlink(missing_ok=True)
            print(f"Figure {number}: nothing measured, not drawn")


if __name__ == "__main__":
    main()
