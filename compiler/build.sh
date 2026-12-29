#!/usr/bin/env bash
# Build opt and llc with the VecMap pass (build/llvm/bin) and the user library
# (build/vmap-user/libvmap_user.a). Needs `scripts/fetch_sources.sh llvm`.
# Run it again after a change in compiler/llvm; it compiles only what changed.
set -euo pipefail
[[ ${1:-} != -h && ${1:-} != --help ]] || { sed -n '2,4p' "$0"; exit 0; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
JOBS=${JOBS:-$(nproc)}
[[ -d $ROOT/src/llvm-project ]] || { echo "src/llvm-project is missing; run scripts/fetch_sources.sh llvm" >&2; exit 1; }

# compiler/llvm holds the source files of the pass at their places in llvm/.
(cd "$ROOT/compiler/llvm" && find . -type f -print0) | while IFS= read -r -d '' file; do
  cmp -s "$ROOT/compiler/llvm/$file" "$ROOT/src/llvm-project/llvm/$file" ||
    cp "$ROOT/compiler/llvm/$file" "$ROOT/src/llvm-project/llvm/$file"
done

cmake -G Ninja -S "$ROOT/src/llvm-project/llvm" -B "$ROOT/build/llvm" -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_TARGETS_TO_BUILD=X86 -DLLVM_ENABLE_ASSERTIONS=ON -DLLVM_INCLUDE_BENCHMARKS=OFF \
  -DLLVM_INCLUDE_EXAMPLES=OFF
cmake --build "$ROOT/build/llvm" -j "$JOBS" --target opt llc FileCheck not count llvm-config llvm-readobj
"$ROOT/build/llvm/bin/llvm-lit" -q "$ROOT"/src/llvm-project/llvm/test/Transforms/LoopVectorize/vmap-*.ll

cmake -S "$ROOT/compiler/vmap-user-library" -B "$ROOT/build/vmap-user" "-DVMAP_DIR=$ROOT/runtime/vmap-ul"
cmake --build "$ROOT/build/vmap-user" -j "$JOBS"
ctest --test-dir "$ROOT/build/vmap-user" --output-on-failure
