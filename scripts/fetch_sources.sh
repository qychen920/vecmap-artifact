#!/usr/bin/env bash
# Prepare all sources in src/ (git-ignored).
#
#   scripts/fetch_sources.sh [COMPONENT ...]
#
# COMPONENT: linux llvm graph-rw graph-db M-Interp embed-lookup (default: all)
#
# linux and llvm are downloaded, and so are the LDBC driver and client of graph-db.
# linux is the unmodified kernel of the mmap baseline; the VecMap kernel is in
# kernel/. compiler/build.sh adds the pass to llvm.
#
# The workloads are copied from workloads/ and need no download:
#   src/<workload>/origin-code    a copy of "origin code"
#   src/<workload>/modified-code  the same with "modified code/modified.patch",
#                                 ready for the LLVM pass; M-Interp needs none
# After a change in workloads/, delete src/<workload> and run this again.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT/src
export GIT_CEILING_DIRECTORIES=$SRC  # git apply must not find the repository around src/
[[ ${1:-} != -h && ${1:-} != --help ]] || { sed -n '2,17p' "$0"; exit 0; }
COMPONENTS=("$@")
[[ $# -gt 0 ]] || COMPONENTS=(linux llvm graph-rw graph-db M-Interp embed-lookup)
mkdir -p "$SRC"
log() { printf '[fetch] %s\n' "$*"; }

# clone_at DIR URL COMMIT [REF]: with REF, a shallow clone of that tag.
clone_at() {
  local dir=$1 url=$2 commit=$3 ref=${4:-}
  if [[ -n $ref ]]; then
    git clone --quiet --depth 1 --branch "$ref" "$url" "$dir"
  else
    git clone --quiet "$url" "$dir"
  fi
  git -C "$dir" -c advice.detachedHead=false checkout --quiet "$commit"
}

apply_patch() {  # DIR PATCH...
  local dir=$1 patch; shift
  for patch in "$@"; do
    [[ -e $patch ]] || continue
    log "  $(realpath --relative-to="$ROOT" "$patch") -> $(realpath --relative-to="$ROOT" "$dir")"
    git -C "$dir" apply --whitespace=nowarn "$patch"
  done
}

exists() {
  [[ -e $1 ]] || return 1
  log "$1 exists; leaving it untouched (delete it to fetch it again)"
}

workload() {  # NAME
  local dir=$SRC/$1 from=$ROOT/workloads/$1
  exists "$dir" && return
  rm -rf "$dir.tmp"
  mkdir -p "$dir.tmp"
  log "  workloads/$1/origin code -> src/$1/origin-code"
  cp -a "$from/origin code" "$dir.tmp/origin-code"
  if [[ -d "$from/modified code" ]]; then
    cp -a "$from/origin code" "$dir.tmp/modified-code"
    apply_patch "$dir.tmp/modified-code" "$from/modified code/modified.patch"
  fi
  mv "$dir.tmp" "$dir"
}

for component in "${COMPONENTS[@]}"; do
  log "$component"
  case "$component" in
    linux)
      exists "$SRC/linux" && continue
      clone_at "$SRC/linux" https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git v6.15-rc7 v6.15-rc7 ;;
    llvm)
      exists "$SRC/llvm-project" && continue
      clone_at "$SRC/llvm-project" https://github.com/llvm/llvm-project.git llvmorg-21.1.8 llvmorg-21.1.8 ;;
    graph-rw | M-Interp | embed-lookup)
      workload "$component" ;;
    graph-db)
      workload graph-db
      # The LDBC driver and the LiveGraph client; the same for all versions.
      exists "$SRC/ldbc_snb_driver" ||
        clone_at "$SRC/ldbc_snb_driver" https://github.com/ldbc/ldbc_snb_driver.git \
          52ca57afb4c407a5616523e72e74f0906efe33cb
      if ! exists "$SRC/ldbc_snb_implementations"; then
        clone_at "$SRC/ldbc_snb_implementations" https://github.com/TriCache-OSDI-AE/ldbc_snb_implementations.git \
          699276c0c5c6aacd37825e3c985062b2186229d6
        apply_patch "$SRC/ldbc_snb_implementations" "$ROOT/workloads/graph-db/client/ldbc-client-thrift-0.16.patch"
      fi ;;
    *) echo "unknown component: $component" >&2; exit 2 ;;
  esac
done
log "done; sources are in $SRC"
