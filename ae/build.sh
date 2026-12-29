#!/usr/bin/env bash
# Build the evaluated programs from src/ (see `make sources`) into build/bin/.
#
#   ae/build.sh [--programs LIST] [WORKLOAD ...]      (default: all four)
#
# LIST names the programs to build, separated by commas (default: origin,vecmap):
#   origin    the origin code, for the systems mmap and mmap-fl
#   vecmap    the modified code (M-Interp: the origin code) with the vector
#             page faults inserted by the LLVM pass; needs compiler/build.sh
#   modified  the modified code as it is, without vector page faults; for tests
#
# Needs no root. The kernel and its module are separate: `make kernel`.
set -euo pipefail
source "$(dirname "$0")/lib.sh"
PROGRAMS=(origin vecmap)
while [[ ${1:-} == -* ]]; do
  case "$1" in
    --programs) IFS=, read -r -a PROGRAMS <<< "${2:-}"; shift 2 ;;
    -h|--help) sed -n '2,12p' "$0"; exit 0 ;;
    *) die "unknown option $1" ;;
  esac
done
WORKLOADS=("$@")
[[ $# -gt 0 ]] || WORKLOADS=("${AE_WORKLOADS[@]}")
for program in "${PROGRAMS[@]}"; do
  [[ " origin vecmap modified " == *" $program "* ]] || die "unknown program $program"
done

SRC=$AE_ROOT/src BUILD=$AE_ROOT/build JOBS=${JOBS:-$(nproc)}
mkdir -p "$BUILD/bin"

install_binary() {  # FILE NAME
  # The device path is compiled into every program that calls VecMap.
  local calls=no expected=no
  if grep -q /dev/mybdev "$1"; then calls=yes; fi
  if [[ $2 == *-vecmap ]]; then expected=yes; fi
  [[ $calls == "$expected" ]] || die "$1 should $([[ $expected == yes ]] || echo 'not ')contain VecMap calls"
  install -m 755 "$1" "$BUILD/bin/$2"
  say "built build/bin/$2"
}

# prepare WORKLOAD PROGRAM: sets TREE, OUT and OBJECT. OBJECT is empty except
# for "vecmap", where it holds the output of the LLVM pass: the loop that replaces
# batch_load.
prepare() {
  local version=modified width=128
  if [[ $1 == M-Interp ]]; then version=origin width=64; fi  # needs no modified code
  local marked="$AE_ROOT/workloads/$1/$version code/pfpa/batch_load.ll"
  if [[ $2 == origin ]]; then version=origin; fi
  TREE=$SRC/$1/$version-code OUT=$BUILD/$1-$2 OBJECT=
  if [[ $2 == vecmap && $1 != embed-lookup ]]; then  # see build_embed_lookup
    OBJECT=$OUT/batch_load.o
    mkdir -p "$OUT"
    "$AE_ROOT/compiler/instrument.sh" "$marked" "$OBJECT" "$width"
  fi
  [[ -d $TREE ]] || die "$TREE is missing; run make sources"
}

# run_cmake TARGET [OPTION ...]
run_cmake() {
  local target=$1; shift
  cmake -S "$TREE" -B "$OUT" -DCMAKE_BUILD_TYPE=Release "-DBATCH_LOAD_OBJECT=$OBJECT" "$@"
  cmake --build "$OUT" -j "$JOBS" --target "$target"
}

build_graph_rw() {
  run_cmake deepwalk
  install_binary "$OUT/bin/deepwalk" "deepwalk-$1"
}

build_M_Interp() {
  run_cmake graphics-workload
  install_binary "$OUT/graphics-workload" "graphics-workload-$1"
}

build_graph_db() {
  run_cmake snb_server -DWITH_TRICACHE=OFF \
    "-DCMAKE_C_COMPILER=${CLANG:-clang-13}" "-DCMAKE_CXX_COMPILER=${CLANGXX:-clang++-13}"
  install_binary "$OUT/snb_server" "snb_server-$1"
}

build_embed_lookup() {
  [[ -n ${PROTOC:-} ]] || command -v protoc >/dev/null || die "protoc is missing; install protobuf-compiler or set PROTOC"
  local options=(--release --locked --jobs "$JOBS" --bin qdrant --target-dir "$OUT/target")
  if [[ $1 == vecmap ]]; then
    # The loop is in the Rust source, so the pass runs on the IR of the whole
    # program, at link time. Unrolled, the loop would not be recognized.
    local file=lib/segment/src/vector_storage/dense/immutable_dense_vectors.rs line
    line=$(grep -n '\*value = unsafe' "$TREE/$file" | cut -d: -f1)
    (cd "$TREE" && PFPA=$(basename $file):$line VMAP_WIDTH=64 CARGO_PROFILE_RELEASE_DEBUG=line-tables-only \
      RUSTFLAGS="-C llvm-args=-unroll-runtime=false" cargo rustc "${options[@]}" -- \
      --emit=llvm-ir -C "linker=$AE_ROOT/compiler/link_instrumented.sh")
    strip --strip-debug "$OUT/target/release/qdrant"
  else
    (cd "$TREE" && cargo build "${options[@]}")
  fi
  install_binary "$OUT/target/release/qdrant" "qdrant-$1"
}

# The clients are the same for all programs.
client_graph_db() {
  local maven=(mvn --batch-mode --quiet "-Dmaven.repo.local=$BUILD/maven" -DskipTests)
  (cd "$SRC/ldbc_snb_driver" && "${maven[@]}" install)
  (cd "$SRC/ldbc_snb_implementations" && "${maven[@]}" --projects livegraph --also-make package)
  install -m 644 "$SRC/ldbc_snb_implementations/livegraph/target/livegraph-0.3.5-SNAPSHOT.jar" \
    "$BUILD/bin/livegraph-client.jar"
  say "built build/bin/livegraph-client.jar"
}
client_embed_lookup() {
  g++ -std=c++20 -O3 -pthread "$AE_ROOT/workloads/embed-lookup/client/run_spacev1b.cpp" \
    -o "$BUILD/bin/qdrant-client" -lcurl
  say "built build/bin/qdrant-client"
}
client_graph_rw() { :; }
client_M_Interp() { :; }

for workload in "${WORKLOADS[@]}"; do
  [[ " ${AE_WORKLOADS[*]} " == *" $workload "* ]] || die "unknown workload $workload"
  for program in "${PROGRAMS[@]}"; do
    if [[ $workload == M-Interp && $program == modified ]]; then
      say "M-Interp has no modified code: the LLVM pass accepts its origin code"
      continue
    fi
    say "building $workload $program"
    prepare "$workload" "$program"
    "build_${workload//-/_}" "$program"
  done
  "client_${workload//-/_}"
done
say "done"
