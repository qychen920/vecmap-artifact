#!/usr/bin/env bash
# Linker for a Rust program whose page-fault-prone loop is in its own source.
#
#   PFPA=FILE.rs:LINE [VMAP_WIDTH=64] cargo rustc ... -- --emit=llvm-ir -C linker=compiler/link_instrumented.sh
#
# rustc calls it with the arguments of the linker, after it wrote the optimized
# LLVM IR of the whole program (needs lto = "fat" and line tables). The script
# marks the load at PFPA in this IR, runs the pass with instrument.sh, and links
# the result in place of the object that rustc compiled from the same IR.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
ARGS=("$@") PROGRAM='' OBJECT=''
for i in "${!ARGS[@]}"; do
  case "${ARGS[i]}" in
    -o) PROGRAM=${ARGS[i + 1]} ;;
    *-cgu.0.rcgu.o) [[ -z $OBJECT ]] || { echo "more than one object; is lto = \"fat\" set?" >&2; exit 1; }
                    OBJECT=$i ;;
  esac
done
[[ -n $OBJECT && -s $PROGRAM.ll ]] || { echo "found no object or no $PROGRAM.ll to instrument" >&2; exit 1; }

"$ROOT/compiler/mark_pfpa.py" --ir "$PROGRAM.ll" "$PFPA" -o "$PROGRAM.marked.ll"
rm "$PROGRAM.ll"
LLC_FLAGS="-function-sections -data-sections" \
  "$ROOT/compiler/instrument.sh" "$PROGRAM.marked.ll" "$PROGRAM.vecmap.o" "${VMAP_WIDTH:-128}"
rm "$PROGRAM.marked.ll"
ARGS[OBJECT]=$PROGRAM.vecmap.o
cc "${ARGS[@]}" -lstdc++
rm "$PROGRAM.vecmap.o"
