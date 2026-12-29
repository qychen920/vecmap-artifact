# Shared by the ae/ scripts; source it, do not run it.

AE_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
AE_ROOT=$(dirname "$AE_DIR")
AE_WORKLOADS=(graph-rw M-Interp graph-db embed-lookup)
AE_RATIOS=(12.5 25 50 75)
# Figures 13 and 14: a sweep of one workload, with its own list of points.
AE_SWEEPS=(client-threads adaptive-policy)
AE_CLIENT_THREADS=(22 44 88 176 352)
AE_POLICIES=(adaptive always)

die() { printf 'error: %s\n' "$*" >&2; exit 1; }
say() { printf '[ae] %s\n' "$*"; }

# AE_OVERRIDES (used by ae/smoke.sh) wins over config.env, which wins over
# the defaults.
load_config() {
  local file
  for file in "$AE_DIR/config.env" "${AE_OVERRIDES:-}"; do
    # shellcheck disable=SC1090
    if [[ -n $file && -f $file ]]; then source "$file"; fi
  done
  # shellcheck source=defaults.env
  source "$AE_DIR/defaults.env"
}

canonical_system() {
  case "$1" in
    mmap) echo mmap ;;
    mmap-fl) echo mmap-fl ;;
    vecmap) echo vecmap ;;
    *) return 1 ;;
  esac
}

kernel_for() {
  if [[ $1 == mmap ]]; then echo "$AE_KERNEL_MMAP"; else echo "$AE_KERNEL_VECMAP"; fi
}

# The program of ae/build.sh that a system runs. mmap and mmap-fl run the same
# one; only the kernel differs.
variant_for() {
  case "$1" in
    vecmap) echo vecmap ;;
    *) echo origin ;;
  esac
}

uses_device() { [[ $1 == vecmap ]]; }

# The workload that a sweep runs; other names stay as they are.
base_workload() {
  case "$1" in
    client-threads) echo graph-db ;;
    adaptive-policy) echo embed-lookup ;;
    *) echo "$1" ;;
  esac
}

swap_in_use() { [[ $(wc -l < /proc/swaps) -gt 1 ]]; }

# systemd arguments that select the user's own manager, or the system's for root.
systemd_scope_args() {
  if [[ $EUID -eq 0 ]]; then echo --system; else echo --user; fi
}
