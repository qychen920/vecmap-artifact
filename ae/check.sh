#!/usr/bin/env bash
# Check that this machine and account can run the experiments. Changes nothing
# except that it drops the page cache once, to test that step.
#
#   ae/check.sh [--quiet] SYSTEM [WORKLOAD|all]
#
# Prints every problem with the way to fix it; exits 1 if there is one.
set -euo pipefail
source "$(dirname "$0")/lib.sh"

QUIET=0
case "${1:-}" in
  --quiet) QUIET=1; shift ;;
  -h|--help) sed -n '2,7p' "$0"; exit 0 ;;
esac
[[ $# -ge 1 && $# -le 2 ]] || { sed -n '5p' "$0" >&2; exit 2; }
SYSTEM=$(canonical_system "$1") || die "unknown system $1"
WORKLOADS=("${2:-all}")
[[ ${WORKLOADS[0]} != all ]] || WORKLOADS=("${AE_WORKLOADS[@]}")
WORKLOADS[0]=$(base_workload "${WORKLOADS[0]}")
[[ " ${AE_WORKLOADS[*]} " == *" ${WORKLOADS[0]} "* ]] || die "unknown workload ${WORKLOADS[0]}"
load_config
VARIANT=$(variant_for "$SYSTEM")
PROBLEMS=0

ok() { [[ $QUIET == 1 ]] || printf '  ok       %s\n' "$1"; }
problem() { PROBLEMS=$((PROBLEMS + 1)); printf '  PROBLEM  %s\n           -> %s\n' "$1" "$2"; }
# check DESCRIPTION FIX COMMAND...
check() {
  local what=$1 fix=$2; shift 2
  if "$@" >/dev/null 2>&1; then ok "$what"; else problem "$what" "$fix"; fi
}
readable() { check "can read $1" "set the data paths in ae/config.env; see ae/defaults.env" test -r "$1"; }
writable_store() {
  check "can write $1" "the server opens its store read-write; ask the machine's owner for access" \
    test -d "$1" -a -w "$1"
  if [[ -d $1 ]] && find "$1" ! -writable -print -quit 2>/dev/null | grep -q .; then
    problem "some files in $1 are read-only for you" "ask the machine's owner for access"
  fi
}
no_swap() { ! swap_in_use; }
free_memory() { [[ $(awk '/^MemTotal/ {print $2}' /proc/meminfo) -gt $(($1 / 1024)) ]]; }

say "$SYSTEM as $(id -un) on $(uname -r)"
KERNEL=$(kernel_for "$SYSTEM")
check "the running kernel is $KERNEL" "sudo vecmap-boot $([[ $SYSTEM == mmap ]] && echo mmap || echo vecmap), then log in again" \
  test "$(uname -r)" = "$KERNEL"
check "swap is off" "sudo swapoff -a (the admin setup does this at boot)" no_swap
check "results directory is writable" "set AE_RESULTS in ae/config.env" \
  bash -c 'mkdir -p "$1" && test -w "$1"' _ "$AE_RESULTS"
if [[ -n $AE_FIGURE_DATA ]] && ! { mkdir -p "$AE_FIGURE_DATA" && test -w "$AE_FIGURE_DATA"; } 2>/dev/null; then
  printf '  note     cannot write %s: runs will not update the figures\n' "$AE_FIGURE_DATA"
fi
for tool in python3 systemd-run curl ss flock; do
  check "$tool is installed" "install $tool" command -v "$tool"
done
# shellcheck disable=SC2086
check "can drop the page cache" "run ae/admin/setup.sh as root, or set AE_DROP_CACHES" $AE_DROP_CACHES
if uses_device "$SYSTEM"; then
  check "can open $AE_DEVICE" "load the module (modprobe vmapk_driver) and join the group vecmap-ae; then log in again" \
    test -r "$AE_DEVICE" -a -w "$AE_DEVICE"
  check "vmapk_driver checks its requests (version *-checked)" "build and load the driver of this repository" \
    grep -q -- '-checked$' /sys/module/vmapk_driver/version
fi

for workload in "${WORKLOADS[@]}"; do
  [[ $QUIET == 1 ]] || say "$workload"
  case "$workload" in
    graph-rw)
      binaries=("deepwalk-$VARIANT"); cpus=$AE_GRAPH_RW_CPUS; limits=$AE_GRAPH_RW_MEMORY
      readable "$AE_GRAPH_RW_DATA"; readable "$AE_GRAPH_RW_CACHE.0" ;;
    M-Interp)
      binaries=("graphics-workload-$VARIANT"); cpus=$AE_M_INTERP_CPUS; limits=$AE_M_INTERP_MEMORY
      readable "$AE_M_INTERP_BTF"; readable "$AE_M_INTERP_INPUT" ;;
    graph-db)
      binaries=("snb_server-$VARIANT"); cpus=$AE_GRAPH_DB_SERVER_CPUS,$AE_GRAPH_DB_CLIENT_CPUS; limits=$AE_GRAPH_DB_MEMORY
      check "java is installed" "install OpenJDK 11" command -v java
      readable "$AE_BIN/livegraph-client.jar"
      readable "$AE_GRAPH_DB_SNB/substitution_parameters"; readable "$AE_GRAPH_DB_SNB/social_network"
      writable_store "$AE_GRAPH_DB_STORE" ;;
    embed-lookup)
      binaries=("qdrant-$VARIANT" qdrant-client); cpus=$AE_EMBED_LOOKUP_SERVER_CPUS,$AE_EMBED_LOOKUP_CLIENT_CPUS; limits=$AE_EMBED_LOOKUP_MEMORY
      readable "$AE_EMBED_LOOKUP_QUERY_DIR/query.bin"
      writable_store "$AE_EMBED_LOOKUP_STORE" ;;
  esac
  for binary in "${binaries[@]}"; do
    check "$binary is built and its libraries are found" "ae/build.sh $workload, or set AE_BIN" \
      bash -c 'test -x "$1" && ! ldd "$1" 2>/dev/null | grep -q "not found"' _ "$AE_BIN/$binary"
  done
  check "DRAM exceeds the largest memory limit" "this workload needs more DRAM" free_memory "${limits##* }"
  read -r MANAGER < <(systemd_scope_args)
  check "can start a scope with CPUs $cpus and a memory limit" \
    "run ae/admin/setup.sh as root, log in again, and check the *_CPUS settings" \
    systemd-run "$MANAGER" --scope --quiet --collect -p "AllowedCPUs=$cpus" -p MemoryHigh=1073741824 -- \
      python3 "$AE_DIR/scope_exec.py" --cpus "$cpus" --memory-high 1073741824 -- true
done

if [[ $PROBLEMS -gt 0 ]]; then
  say "$PROBLEMS problem(s) found"
  exit 1
fi
[[ $QUIET == 1 ]] || say "ready"
