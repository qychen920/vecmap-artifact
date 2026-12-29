#!/usr/bin/env python3
"""Once per second, record a cgroup's memory and the disks' read counters."""
import argparse
import os
import time


def member_disks(path):
    """Block devices under the file system that holds path (RAID/LVM members)."""
    number = os.stat(path).st_dev
    pending = [os.path.realpath(f"/sys/dev/block/{os.major(number)}:{os.minor(number)}")]
    disks = []
    while pending:
        node = pending.pop()
        slaves = os.path.join(node, "slaves")
        below = os.listdir(slaves) if os.path.isdir(slaves) else []
        if below:
            pending += [os.path.realpath(os.path.join(slaves, name)) for name in below]
        elif os.path.exists(node):
            disks.append(os.path.basename(node))
    return sorted(set(disks))


def completed_reads(disks):
    total = 0
    with open("/proc/diskstats") as handle:
        for line in handle:
            fields = line.split()
            if fields[2] in disks:
                total += int(fields[3])
    return total


def memory(cgroup):
    with open(cgroup + "/memory.stat") as handle:
        stat = dict(line.split() for line in handle)
    with open(cgroup + "/memory.current") as handle:
        return int(handle.read()), int(stat["anon"]), int(stat["file"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--record", required=True, help="cgroup path file written by scope_exec.py")
    parser.add_argument("--data", required=True, help="path on the disks to observe")
    parser.add_argument("--disks", default="", help="space-separated names; default: found from --data")
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    disks = args.disks.split() or member_disks(args.data)
    while not os.path.exists(args.record):
        time.sleep(0.05)
    with open(args.record) as handle:
        cgroup = handle.read().strip()

    with open(args.out, "w", buffering=1) as out:
        out.write(f"# disks={' '.join(disks)}\n")
        out.write("epoch,memory_current,anon,file,reads_completed\n")
        while True:
            try:
                sample = memory(cgroup)
            except OSError:  # the scope has ended
                break
            out.write(",".join(map(str, (f"{time.time():.3f}", *sample, completed_reads(disks)))) + "\n")
            time.sleep(1)


if __name__ == "__main__":
    main()
