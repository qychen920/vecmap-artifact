# VecMap artifact

VecMap batches the page faults of memory-mapped files. A loop that reads many
file pages hands the addresses of one batch to the kernel, which reads all
missing pages at once, so a single thread keeps many SSD reads in flight. We
call this a vector page fault. An LLVM pass inserts the calls.

This repository contains what is needed to reproduce Figures 11, 12, 13 and 14
of the submitted paper.

| Goal | Where |
|---|---|
| Draw the four figures from your measurements | [below](#draw-the-figures) |
| See the origin code and the modified code of each workload | [`workloads/README.md`](workloads/README.md) |
| Insert vector page faults with the LLVM pass | [`compiler/README.md`](compiler/README.md) |
| Run the experiments on a prepared server | [`ae/README.md`](ae/README.md) |

## Layout

```
ae/          build, check and run the experiments, compare them with the paper
runtime/     vmap-ul: libvmap.a, the runtime below the user library of the pass
kernel/      the complete VecMap kernel: Linux 6.15-rc7 with our changes and the module
compiler/    the source of the LLVM pass (for LLVM 21.1.8), and the user library that it calls
workloads/   the four applications: origin code, and patches for the modified code
figures/     plotting scripts of Figures 11 to 14, and the paper's numbers
scripts/     fetch_sources.sh: downloads LLVM and Linux, and copies the workloads into src/
```

## Draw the figures

Needs GNU make and [uv](https://docs.astral.sh/uv/getting-started/installation/),
which downloads the Python interpreter, or Python 3.10 or newer with `venv`.

```bash
make figures
```

On macOS, git warns that some files in `kernel/` differ only in upper and lower
case. The figures do not use them.

This draws Figures 11 to 14 from the values that `ae/run.sh` measured, and only
from them; what was not measured is left out. So run an experiment first, see
[`ae/README.md`](ae/README.md#for-reviewers). `ae/run.sh` also draws the figures
after every run, once `make figures` has set up the Python environment.

The figures are written to `figures/measured/`, one PDF file each, named
`Figure <number>-<title>.pdf` with the number and the title of the paper.

| Directory | Content |
|---|---|
| `figures/measured/` | the figures of your measurements; not in git |
| `figures/measured/data/` | the measured values behind them |
| `figures/src/scripts/` | the plotting scripts, one per figure |
| `figures/src/data/` | the paper's numbers; runs do not change them |

| File in both `data/` | Figure | Content |
|---|---|---|
| `figure11.csv` | 11 | Graph-RW and M-Interp: time and read IOPS |
| `figure12.csv` | 12 | Graph-DB and Embed-Lookup: throughput, IOPS, latency |
| `figure13.csv` | 13 | Graph-DB with 22 to 352 client threads |
| `figure14-summary.csv`, `figure14-timeline.csv` | 14 | Embed-Lookup without memory limit: adaptive policy |

## Build

```bash
make sources        # LLVM, Linux and the LDBC client (downloads), and the workloads, into src/
make compiler       # LLVM with our pass and the user library, into build/
make workloads      # the programs, into build/bin/
make kernel         # the VecMap kernel and its module, into build/kernel/
```

Packages on Ubuntu 22.04:

```bash
sudo apt-get install build-essential cmake ninja-build clang-13 rsync maven openjdk-11-jdk protobuf-compiler \
  thrift-compiler libthrift-dev libtbb-dev libomp-dev libboost-all-dev zlib1g-dev \
  openmpi-bin libopenmpi-dev libcurl4-openssl-dev \
  flex bison bc libssl-dev libelf-dev dwarves          # plus Rust (rustup) for Qdrant
```

### Build the kernels

`kernel/` is the complete source of the VecMap kernel: Linux 6.15-rc7 with our
changes. `scripts/fetch_sources.sh linux` downloads the unmodified source, and
`diff -r --no-dereference src/linux kernel` then shows everything we changed. The changes are the batched page fault, the range-locked
page cache index and the sharded LRU lists (the "FL" in "mmap + FL"), a
presence check that does not mark pages as accessed, and the VecMap module in
`kernel/drivers/misc/vecmap/`.

```bash
make -j"$(nproc)" kernel                      # into build/kernel/, with vecmap_defconfig
sudo make -C kernel O=$PWD/build/kernel modules_install install
```

`vecmap_defconfig` is the configuration of our server with the module enabled.
The new kernel is called `6.15.0-rc7+`. Building needs about 25 GB.

#### Enable the VecMap module in your own configuration

The module is off unless the configuration selects it. To start from the
configuration of your machine instead of `vecmap_defconfig`:

```bash
mkdir -p build/kernel
cp /boot/config-$(uname -r) build/kernel/.config
config="kernel/scripts/config --file build/kernel/.config"
$config --module VECMAP                       # CONFIG_VECMAP=m
$config --disable LRU_GEN --enable MEMCG      # needed by the sharded LRU
$config --set-str LOCALVERSION +              # the kernel name that ae/ expects
$config --set-str SYSTEM_TRUSTED_KEYS "" --set-str SYSTEM_REVOCATION_KEYS ""   # Ubuntu, Debian
make -C kernel O=$PWD/build/kernel olddefconfig
grep -E "CONFIG_(VECMAP|LRU_GEN|MEMCG)[= ]" build/kernel/.config   # =m, is not set, =y
make -j"$(nproc)" kernel                      # keeps an existing build/kernel/.config
sudo make -C kernel O=$PWD/build/kernel modules_install install
```

In `make -C kernel O=$PWD/build/kernel menuconfig` the option is under *Device Drivers > Misc devices > VecMap
vector page faults (/dev/mybdev)*; press `M`. It needs x86-64. The other changes
have no option of their own; see the next section.

Boot the kernel and load the module:

```bash
sudo modprobe vmapk_driver                    # creates /dev/mybdev
```

If this kernel already runs without the module, `make module` builds only the
module and `sudo insmod build/module/vmapk_driver.ko` loads it. Read
[`kernel/drivers/misc/vecmap/README.md`](kernel/drivers/misc/vecmap/README.md)
before you give anyone access to `/dev/mybdev`: it is a research prototype.

#### Enable the sharding of the LRU lists and the page cache index (XArray)

Neither depends on the VecMap module; `mmap-fl` uses them too.

- **LRU lists:** decided at compile time. They are sharded only with
  `CONFIG_LRU_GEN` off and `CONFIG_MEMCG=y`; the LRU lists of file pages then have
  32 shards (`NR_FILE_LRU_SHARDS` in `kernel/include/linux/mmzone.h`).
  `vecmap_defconfig` is set up this way. Many distributions turn
  `CONFIG_LRU_GEN` on, which disables the sharding without any message.
- **Page cache index:** enabled per file, and only on ext4. The absolute path of
  the file must be in the table `path_configs` in `ext4_file_open()`,
  `kernel/fs/ext4/file.c`. Any other file uses one ordinary XArray, without any
  message. The table has the paths of our server. On another machine, add your
  data files and build the kernel again:

```c
/* path (may contain one *), size in 4 KB pages (0: the file size at open), shards */
{ "/data/vecmap/knightking/g500_big.cache.0", 0, 512 },
{ "/data/vecmap/btf_data.btf", 0, 512 },
{ "/data/vecmap/livegraph/livegraph_300g/graph.mmap", 0, 512 },
```

After the file has been opened, `sudo dmesg | grep "init range xarray"` prints a
line for each file with a sharded index. The table has only a 10 % subset of the
Qdrant data, not the full store of Embed-Lookup (`qdrant-spacev1b`), so
Embed-Lookup in Figures 12 and 14 runs without a sharded index on this kernel.

#### The kernel of the mmap baseline

`mmap` runs on the unmodified Linux 6.15-rc7, a second kernel with the name
`6.15.0-rc7`:

```bash
scripts/fetch_sources.sh linux                # into src/linux
cd src/linux
cp ../../kernel/arch/x86/configs/vecmap_defconfig .config
scripts/config --set-str LOCALVERSION "" --enable NUMA_BALANCING --enable NUMA_BALANCING_DEFAULT_ENABLED
make olddefconfig
make -j"$(nproc)" && sudo make modules_install install
```

These options reproduce the configuration of our baseline kernel, which differs
from the VecMap kernel in NUMA balancing.

## Licenses

Our own code is under Apache-2.0, see [`LICENSE`](LICENSE): `ae/`, `scripts/`,
`figures/`, `runtime/`, `compiler/` without `compiler/llvm/`, and `M-Interp`. The
rest keeps its license. `kernel/` is GPL-2.0, like Linux, including our module and
changes, and `compiler/llvm/` is Apache-2.0 with LLVM
exception, like LLVM. Each application in `workloads/` keeps its license, which is
in its `origin code/` directory: MIT for KnightKing and LiveGraph-snb,
Apache-2.0 for LiveGraph and Qdrant. The libraries that they include have their
own. `M-Interp` includes TinyEXR (BSD). Our patches have the
license of the project they change.
