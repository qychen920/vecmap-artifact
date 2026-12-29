# The LLVM pass

```
batch_load.cpp ──mark_pfpa.py──> batch_load.ll ──instrument.sh──> batch_load.o ──> application
  (modified code)             (marked, in this repo)      (pass + user library)
```

1. **Mark.** The load that causes the page faults carries `!vecmap.pfpa` metadata.
   The marked files are in `workloads/*/*/pfpa/`, so no profiling is needed. Qdrant
   is marked during its build, see below.
2. **Vectorize.** Our extension of the loop vectorizer of LLVM 21.1.8 replaces the loop with
   one that calls `vmap_vpf` for up to 128 iterations at a time (64 for `M-Interp`
   and Qdrant). A shorter last batch uses the same call.
3. **Link.** The object also contains the user library and replaces the
   application's `batch_load` object.

`ae/build.sh` does all this for the four workloads. The rest of this file is for
building the pass alone and using it on other code.

## Source of the pass

The pass is an extension of LLVM's loop vectorizer, so it is not a separate plugin.
`llvm/` holds the complete source files that we changed or added, at their places
in the `llvm/` directory of LLVM 21.1.8:

| File in `llvm/lib/Transforms/Vectorize/` | What we added |
|---|---|
| `LoopVectorizationLegality.cpp` (and `.h`) | finds the marked load, and checks that its loop can be batched |
| `LoopVectorize.cpp` (and `.h`), `VPRecipeBuilder.h` | the options, the batch width, and the plan with the vector page fault |
| `VPlanRecipes.cpp`, `VPlan.h` | the recipes that generate the call of `vmap_vpf` and its fallback |
| `VPlan.cpp`, `VPlanAnalysis.cpp`, `VPlanValue.h`, `VPlanVerifier.cpp` | support for the new recipes |

`llvm/test/Transforms/LoopVectorize/vmap-vpf-vplan.ll` is the test. After a build,
`git -C src/llvm-project diff` shows our changes to the existing files.

## Compile the pass

Needs CMake, Ninja, a C++17 compiler, Python 3 and about 4 GB.

```bash
scripts/fetch_sources.sh llvm     # LLVM 21.1.8, into src/llvm-project
compiler/build.sh                 # copies compiler/llvm into it, builds, runs the tests
```

This writes `opt` and `llc` to `build/llvm/bin/` and the user library to
`build/vmap-user/libvmap_user.a`. To change the pass, edit the files in
`compiler/llvm/` and run `compiler/build.sh` again.

## Use the pass

Put the page-fault-prone load in a simple loop, here in `batch_load.c`. It reads one
address per iteration from an array and stores the loaded value in another array
that does not overlap (`restrict`):

```c
#include <stddef.h>
void batch_load(const int *const *addresses, int *restrict values, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        values[i] = *addresses[i];
}
```

```bash
# 1. Mark the load on line 5. Writes LLVM IR. Needs clang 21.
CLANG21=clang-21 compiler/mark_pfpa.py batch_load.c:5 -o batch_load.ll
# 2. Run the pass, at most 128 addresses per batch, and compile the result.
compiler/instrument.sh batch_load.ll batch_load.o 128
# 3. Link the object into the program. It contains the user library.
g++ main.o batch_load.o -o program -pthread
```

The marked files of the workloads are in the repository, so step 1 is only needed
for other code. Step 2 runs

```bash
build/llvm/bin/opt -passes=loop-vectorize -vmap-vpf-width=128 batch_load.ll -o batch_load.bc
```

and then `llc`. It stops with an error if the pass inserted no call. With
`KEEP_IR=1` it also writes the IR after the pass; look for `@vmap_vpf`. For the reason
why a loop was not accepted, add `-pass-remarks-analysis=loop-vectorize` to `opt`.

| Option of `opt` | Meaning |
|---|---|
| `-vmap-vpf-width=N` | addresses per batch, a power of two from 2 to 128; 8 if not given |
| `-vmap-vpf-fold-tail=false` | leave a shorter last batch to an ordinary loop instead of `vmap_vpf` |

## Rust programs

Qdrant's loop is in its Rust source. `ae/build.sh` lets rustc 1.94, which also uses
LLVM 21.1.8, write the optimized IR of the whole program, and passes
`link_instrumented.sh` as the linker. The script marks the load by its source line
(`mark_pfpa.py --ir`), runs `instrument.sh`, and links the result instead of the
object from rustc. rustc must not unroll the loop
(`-C llvm-args=-unroll-runtime=false`), and the loaded values must be used, or the
compiler removes the loop. The build takes about half an hour and 10 GB.

## User library

`vmap-user-library/` has one function that the pass calls:

```c
int vmap_vpf(const void *const *addresses, void *values, size_t active_lanes, size_t element_size);
```

It removes duplicate pages, asks the kernel module for the absent ones, faults
them in as one batch and then loads the values. The adaptive policy is in
`vmapul_vpf` of `runtime/vmap-ul`. The function returns
nonzero if the caller must load the values itself, and the generated code does.
`vmap-user-library/include/vmap/vmap.h` documents it.

| Variable | Meaning |
|---|---|
| `VMAP_DEVICE` | device of the kernel module; default `/dev/mybdev` |
| `VMAP_POLICY` | `adaptive` (default), `always` (never skip a batch), `off` (only load) |
| `VMAP_STATS_FILE` | file for the counters of each thread |

Without a usable device the programs still run, with ordinary page faults, and
print one warning.
