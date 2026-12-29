#!/usr/bin/env bash
# Insert vector page faults into marked LLVM IR.
#
#   compiler/instrument.sh MARKED.ll OUT.o [WIDTH]
#
# The patched loop vectorizer turns the loop around the marked load into one
# that calls vmap_vpf for up to WIDTH iterations at a time (a power of two, at most
# 128; default 128). OUT.o also contains the user library, so a program links OUT.o
# in place of the object of the same code and needs no other change. LLC_FLAGS
# holds more options for llc. Run compiler/build.sh first.
set -euo pipefail
[[ $# -eq 2 || $# -eq 3 ]] || { sed -n '2,10p' "$0"; exit 2; }
MARKED=$1 OUT=$2 WIDTH=${3:-128}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${VMAP_LLVM_BIN:-$ROOT/build/llvm/bin}
LIBRARY=${VMAP_USER_LIBRARY:-$ROOT/build/vmap-user/libvmap_user.a}
for file in "$BIN/opt" "$BIN/llc" "$LIBRARY"; do
  [[ -e $file ]] || { echo "$file is missing; run compiler/build.sh" >&2; exit 1; }
done
WORK=$(mktemp -d -p "$(dirname "$OUT")"); trap 'rm -rf "$WORK"' EXIT

grep -q '!vecmap.pfpa' "$MARKED" || { echo "$MARKED has no marked load" >&2; exit 1; }
"$BIN/opt" -passes=loop-vectorize "-vmap-vpf-width=$WIDTH" "$MARKED" -o "$WORK/vectorized.bc"
# shellcheck disable=SC2086
"$BIN/llc" -O2 -relocation-model=pic ${LLC_FLAGS:-} -filetype=obj "$WORK/vectorized.bc" -o "$WORK/vectorized.o"
[[ $(nm -u "$WORK/vectorized.o") == *vmap_vpf* ]] || { echo "the pass did not vectorize $MARKED" >&2; exit 1; }
ld -r -o "$OUT" "$WORK/vectorized.o" --whole-archive "$LIBRARY"
[[ -z ${KEEP_IR:-} ]] || "$BIN/opt" -S "$WORK/vectorized.bc" -o "${OUT%.o}.vectorized.ll"
