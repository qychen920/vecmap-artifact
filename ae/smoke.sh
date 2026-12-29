#!/usr/bin/env bash
# Kick-the-tires test, a few minutes: run one small random walk through the
# same steps as the full experiments (memory limit, cache drop, device).
#
#   ae/smoke.sh SYSTEM        (mmap | mmap-fl | vecmap)
#
# It shows that the setup works. Its times say nothing about performance.
set -euo pipefail
source "$(dirname "$0")/lib.sh"
[[ $# -eq 1 ]] || { sed -n '5p' "$0" >&2; exit 2; }
load_config

SMOKE_DIR=$AE_RESULTS/smoke
THREADS=$(( $(nproc) < 8 ? $(nproc) : 8 ))
VERTICES=8388608            # a power of two; needs 2.5 GB of disk space
mkdir -p "$SMOKE_DIR/data"
if [[ ! -s $SMOKE_DIR/data/graph.data ]]; then
  say "generating a graph with $VERTICES vertices"
  python3 - "$SMOKE_DIR/data/graph.data" "$VERTICES" <<'PY'
import array, os, sys
path, vertices = sys.argv[1], int(sys.argv[2])
step, degree = 65536, 24  # 24 edges of 8 bytes per vertex
mask = int.from_bytes((vertices - 1).to_bytes(4, "little") * step * degree, "little")
with open(path + ".tmp", "wb") as out:
    for first in range(0, vertices, step):
        targets = int.from_bytes(os.urandom(4 * step * degree), "little") & mask
        edges = array.array("I", bytes(8 * step * degree))
        edges[0::2] = array.array("I", [v for v in range(first, first + step) for _ in range(degree)])
        edges[1::2] = array.array("I", targets.to_bytes(4 * step * degree, "little"))
        edges.tofile(out)
os.rename(path + ".tmp", path)
PY
fi

# The walk needs a cache file; the first run of the program creates it.
cat > "$SMOKE_DIR/overrides.env" <<CONFIG
AE_DATA=$SMOKE_DIR/data
AE_RESULTS=$SMOKE_DIR/results
AE_FIGURE_DATA=
AE_GRAPH_RW_DATA=$SMOKE_DIR/data/graph.data
AE_GRAPH_RW_CACHE=$SMOKE_DIR/data/graph.cache
AE_GRAPH_RW_VERTICES=$VERTICES
AE_GRAPH_RW_WALKERS=40000
AE_GRAPH_RW_THREADS=$THREADS
AE_GRAPH_RW_CPUS=0-$((THREADS - 1))
AE_GRAPH_RW_MEMORY="536870912 536870912 536870912 536870912"
CONFIG
if [[ ! -s $SMOKE_DIR/data/graph.cache.0 ]]; then
  say "building the graph cache"
  "$AE_BIN/deepwalk-origin" -g "$SMOKE_DIR/data/graph.data" -c "$SMOKE_DIR/data/graph.cache" \
    -v "$VERTICES" -w 1 -s unweighted -r 0.1 -l 1 -t "$THREADS" > "$SMOKE_DIR/data/build.log" 2>&1 ||
    die "building the cache failed; see $SMOKE_DIR/data/build.log"
fi
AE_OVERRIDES=$SMOKE_DIR/overrides.env "$AE_DIR/run.sh" --force "$1" graph-rw 12.5
say "smoke test passed for $1"
