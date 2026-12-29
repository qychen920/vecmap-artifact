#!/usr/bin/env python3
"""Mark a page-fault-prone load (PFPA) for the LLVM pass.

    compiler/mark_pfpa.py SOURCE:LINE -o OUT.ll [-- CLANG_FLAGS ...]

Compiles SOURCE to LLVM IR with clang 21 ($CLANG21, default clang-21) and adds
!vecmap.pfpa metadata to the load on LINE. If the line first loads an address and
then the value behind it, as in values[i] = *addresses[i], the load of the value
is marked.

    compiler/mark_pfpa.py --ir PROGRAM.ll FILE:LINE -o OUT.ll

Marks every copy of the load of a byte on FILE:LINE in existing IR with line
tables. link_instrumented.sh uses it for Rust programs.

The first form is only needed after a change of the source: the repository contains the
marked files.
"""
import argparse, os, re, subprocess, sys
from pathlib import Path

LOAD = re.compile(r"^  (%[\w.]+) = load (?P<type>[\w ]+), ptr (?P<address>%[\w.]+), .*!dbg !(?P<dbg>\d+)")


def mark_existing(program, location, output):
    """The program can have gigabytes, so read it line by line, and twice."""
    name, line = location.rsplit(":", 1)
    number = r"!(\d+)"
    target = re.compile(rf"^{number} = (?:distinct )?!DILocation\(line: {int(line)},.*scope: {number}")
    inlined = re.compile(rf"^{number} = .*!DILocation\(.*inlinedAt: {number}\)")
    scope = re.compile(rf"^{number} = .*!DI(?:Subprogram|LexicalBlock)\(.*file: {number}")
    file = re.compile(rf'^{number} = !DIFile\(filename: "(?:[^"]*/)?{re.escape(name)}"')
    load = re.compile(rf"^  %\S+ = load i8, ptr .*!dbg {number}")
    loads, targets, parents, files, wanted, last = {}, {}, {}, {}, set(), 0
    with open(program, errors="surrogateescape") as lines:
        for index, text in enumerate(lines):
            if text.startswith("  "):
                if " = load i8, ptr " in text and (m := load.match(text)):
                    loads[index] = int(m[1])
            elif text.startswith("!") and text[1].isdigit():
                last = max(last, int(text[1:text.index(" ")]))
                if "!DILocation(" in text:
                    if m := target.match(text):
                        targets[int(m[1])] = int(m[2])
                    if m := inlined.match(text):
                        parents[int(m[1])] = int(m[2])
                elif m := scope.match(text):
                    files[int(m[1])] = int(m[2])
                elif m := file.match(text):
                    wanted.add(int(m[1]))
    targets = {node for node, parent in targets.items() if files.get(parent) in wanted}
    chosen = set()
    for index, node in loads.items():
        while node is not None and node not in targets:
            node = parents.get(node)
        if node is not None:
            chosen.add(index)
    if not chosen:
        sys.exit(f"{location}: no load of a byte found in {program}")
    with open(program, errors="surrogateescape") as lines, open(output, "w", errors="surrogateescape") as out:
        for index, text in enumerate(lines):
            out.write(text.rstrip("\n") + f", !vecmap.pfpa !{last + 1}\n" if index in chosen else text)
        out.write(f'\n!{last + 1} = !{{!"PROFILED_V1", !"{name}", !"line{line}", !"{name}", i32 {int(line)}}}\n')
    print(f"marked {len(chosen)} copies of the load at {location}")


def main():
    argv, flags = sys.argv[1:], []
    if "--" in argv:
        split = argv.index("--")
        argv, flags = argv[:split], argv[split + 1:]
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("location", metavar="SOURCE:LINE")
    parser.add_argument("-o", "--output", type=Path, required=True)
    parser.add_argument("--ir", type=Path, metavar="PROGRAM.ll")
    args = parser.parse_args(argv)
    if args.ir:
        return mark_existing(args.ir, args.location, args.output)
    source, line = args.location.rsplit(":", 1)
    source = Path(source)

    # The loop must reach the pass in scalar form, with source lines.
    command = [os.environ.get("CLANG21", "clang-21"), "-O2", "-fPIC", "-fno-vectorize", "-fno-slp-vectorize",
               "-fno-unroll-loops", "-gline-tables-only", "-fdebug-compilation-dir=.",
               "-fno-ident", *flags, "-S", "-emit-llvm", "-o", "-", source.name]
    text = subprocess.run(command, cwd=source.parent, check=True, capture_output=True, text=True).stdout
    lines = text.splitlines()

    on_line = {m[1] for m in re.finditer(rf"^!(\d+) = !DILocation\(line: {int(line)},", text, re.M)}
    loads = {i: m for i, l in enumerate(lines) if (m := LOAD.match(l)) and m["dbg"] in on_line}
    results = {m[1] for m in loads.values()}
    indirect = {i: m for i, m in loads.items() if m["address"] in results}
    chosen = indirect or loads
    if len(chosen) != 1:
        sys.exit(f"{args.location}: expected one load to mark, found {len(chosen)}")
    index, load = chosen.popitem()
    function = next(re.search(r"@([\w.$]+)", l)[1] for l in reversed(lines[:index]) if l.startswith("define"))

    node = max(int(n) for n in re.findall(r"^!(\d+) =", text, re.M)) + 1
    lines[index] += f", !vecmap.pfpa !{node}"
    lines.append(f'!{node} = !{{!"PROFILED_V1", !"{function}", !"batch_load", !"{source.name}", i32 {int(line)}}}')
    args.output.write_text("\n".join(lines) + "\n")
    print(f"marked the {load['type']} load of {function} ({args.location}) in {args.output}")


if __name__ == "__main__":
    main()
