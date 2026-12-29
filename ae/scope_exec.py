#!/usr/bin/env python3
"""Check that this cgroup scope has the requested limits, then exec a command.

systemd ignores a limit without an error when the controller is not delegated
to the user. A run without its limit would look valid but measure nothing, so
stop here instead.
"""
import argparse
import os
import resource
import sys


def parse_cpus(spec):
    cpus = set()
    for part in spec.split(","):
        first, _, last = part.partition("-")
        cpus.update(range(int(first), int(last or first) + 1))
    return cpus


def own_cgroup():
    with open("/proc/self/cgroup") as handle:
        for line in handle:
            if line.startswith("0::"):
                return "/sys/fs/cgroup" + line[3:].strip()
    sys.exit("error: cgroup v2 is not mounted")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cpus", required=True)
    parser.add_argument("--memory-high", type=int, help="bytes; omit for no limit")
    parser.add_argument("--record", help="file that receives the cgroup path")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command

    hint = "\nIs the ae/admin setup installed, and did you log in again after it?"
    cgroup = own_cgroup()
    if os.sched_getaffinity(0) != parse_cpus(args.cpus):
        sys.exit(f"error: the CPU set {args.cpus} is not in effect in {cgroup}{hint}")
    if args.memory_high is not None:
        try:
            with open(cgroup + "/memory.high") as handle:
                actual = handle.read().strip()
        except OSError as error:
            sys.exit(f"error: cannot read the memory limit: {error}{hint}")
        page = resource.getpagesize()
        if actual != str(args.memory_high // page * page):
            sys.exit(f"error: memory.high is {actual}, expected {args.memory_high}{hint}")

    # Same open-file limit as the published Qdrant runs, where it is allowed.
    hard = resource.getrlimit(resource.RLIMIT_NOFILE)[1]
    resource.setrlimit(resource.RLIMIT_NOFILE, (hard, hard))

    if args.record:
        with open(args.record + ".tmp", "w") as handle:
            handle.write(cgroup + "\n")
        os.rename(args.record + ".tmp", args.record)
    os.execvp(command[0], command)


if __name__ == "__main__":
    main()
