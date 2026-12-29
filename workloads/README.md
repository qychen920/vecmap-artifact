# Workloads

| Directory | Application | Upstream commit | In the paper |
|---|---|---|---|
| `graph-rw` | KnightKing DeepWalk | `8536086` | Graph-RW, Figure 11 |
| `M-Interp` | our renderer, BTF images | none | M-Interp, Figure 11 |
| `graph-db` | LiveGraph, LDBC SNB Query 3 | `0f55b72` | Graph-DB, Figures 12 and 13 |
| `embed-lookup` | Qdrant, SPACEV1B | `d98e6cdb7` | Embed-Lookup, Figures 12 and 14 |

`origin code/` holds the complete source, including the libraries that upstream has
as submodules, so nothing is downloaded. `scripts/fetch_sources.sh` copies
it to `src/` and applies `modified code/modified.patch` to a second copy.

To see what we changed for `mmap`, compare `origin code/` with the upstream commit
in the table. Qdrant is unchanged, and `M-Interp` is our own
program. The files `.gitmodules` and `.gitattributes` are left out.

| Directory | Copy for the build | Content |
|---|---|---|
| `origin code/` | `src/<workload>/origin-code` | The source code of the workload (or with `mmap` adaptation) |
| `modified code/` | `src/<workload>/modified-code` | After code adaptation |
| `*/pfpa/` | | The code that the pass reads, as LLVM IR with the page-fault-prone accesses already marked. Not for Qdrant, where the build marks the access |

Neither contains any VecMap call. The LLVM pass inserts them.

## Lines changed

| Workload | Origin code | Modified code: lines changed | Of these, program code | Files |
|---|---|---|---|---|
| `graph-rw` (KnightKing) | yes | +169 / -28 | +111 / -25 | 4 |
| `graph-db` (LiveGraph) | yes | +127 / -24 | +90 / -22 | 6 |
| `embed-lookup` (Qdrant) | yes | +8 / -0 | +7 / -0 | 1 |
| `M-Interp` | yes | none needed | 0 | 0 |

Lines added and removed by `modified code/modified.patch`, relative to the origin
code. "Program code" leaves out build files, comments and blank lines.

`M-Interp` has only origin code. The renderer already collects the texel addresses
of 64 locations and loads them in one simple loop
(`applications/batch_load.cpp`), which the pass accepts without a change of the
source.

## Build and run

```bash
scripts/fetch_sources.sh llvm graph-rw         # or make sources for everything
compiler/build.sh                              # LLVM with the pass, user library
ae/build.sh graph-rw                           # into build/bin/
```

| Program | Built from | System in `ae/run.sh` |
|---|---|---|
| `*-origin` | origin code | `mmap` on the unpatched kernel, `mmap-fl` on the patched one |
| `*-vecmap` | modified code (`M-Interp`: origin code) with the LLVM pass | `vecmap` |
| `*-modified` | modified code without the pass (`ae/build.sh --programs modified`) | none; for checking that the modified code is correct |

`ae/build.sh` checks that only `*-vecmap` contains VecMap calls. For the C++
programs, the pass output is an object file that replaces one source file (CMake
option `BATCH_LOAD_OBJECT`). For Qdrant the loop stays in the Rust source, so the
pass runs on the LLVM IR of the whole program when it is linked
(`compiler/link_instrumented.sh`).

The `*-vecmap` programs read `VMAP_DEVICE`, `VMAP_POLICY` and `VMAP_STATS_FILE`; see
[`compiler/README.md`](../compiler/README.md). `ae/run.sh` sets them, and after a
run it checks with the statistics that the inserted calls were executed.
