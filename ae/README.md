# Artifact evaluation

These scripts run the experiments of Figures 11 to 14 as a normal user, on a
machine that `ae/admin/setup.sh` has prepared once as root. The data paths are in
`ae/defaults.env`; `ae/config.env` changes them for one machine.
`ae/admin/reviewer.sh` then creates an ordinary account for reviewers, with SSH keys only.

| System | In the paper | Kernel | Program ([workloads](../workloads/README.md)) |
|---|---|---|---|
| `mmap` | mmap | unpatched 6.15.0-rc7 | origin code |
| `mmap-fl` | mmap + FL | patched 6.15.0-rc7+ | origin code |
| `vecmap` | VecMap | patched 6.15.0-rc7+ | modified code (`M-Interp`: origin code) with the LLVM pass |

| Figure | `ae/run.sh SYSTEM ...` | Points |
|---|---|---|
| 11 | `graph-rw`, `M-Interp` | in-memory ratio 12.5, 25, 50, 75 % |
| 12 | `graph-db`, `embed-lookup` | in-memory ratio 12.5, 25, 50, 75 % |
| 13 | `client-threads` | 22, 44, 88, 176, 352 client threads; 12.5 % in memory |
| 14 | `adaptive-policy` | policies `adaptive` and `always`; no memory limit; the same queries on a cold and then on a warm page cache |

## Log in to our server

Our server is in a campus network. You reach it over [Tailscale](https://tailscale.com/),
a VPN, with an authentication key of ours. You need no Tailscale account, and no
root on your own machine. The key opens only the SSH port of the server.

1. You receive `AUTHKEY`, the name `SERVER` and an SSH key from us. Save the SSH key
   as `ae_key`, and run `chmod 600 ae_key`.

2. Unpack the
   [static Tailscale programs](https://pkgs.tailscale.com/stable/#static) for Linux,
   put them in your `PATH`, and log in:

   ```bash
   S=--socket=$PWD/ts.sock
   tailscaled --tun=userspace-networking --state=mem: $S 2> ts.log &
   tailscale $S up --auth-key=AUTHKEY --hostname=reviewer
   ssh -i ae_key -o ProxyCommand="tailscale $S nc %h %p" reviewer@SERVER
   ```

3. On the server, `cd ~/vecmap-artifact` and start `tmux`. This is your own copy of
   the repository; its settings point to our programs and data.

These commands do not touch a Tailscale installation that you already use.
`--hostname` hides the name of your machine. The server and Tailscale still see
your IP address; if it could identify you, connect from a cloud machine.

## For reviewers

```bash
sudo vecmap-boot mmap           # reboots into the unmodified kernel; log in again after 5 to 15 minutes
ae/check.sh mmap                # is everything in place? says how to fix what is not
ae/smoke.sh mmap                # a small run through all steps (about a minute)
ae/run.sh --dry-run mmap        # show the exact commands of the full runs
ae/run.sh mmap graph-rw 75      # one run
ae/run.sh mmap                  # Figures 11 and 12; continues after an interruption
ae/plot.sh                      # table and charts next to the paper's numbers
make figures                    # Figures 11 to 14 with your measurements, in figures/measured/
```

The figures in `figures/measured/` contain only what you measured; other bars and
lines are missing, and so are the speedups until `mmap` has run at that point.
The last run of a point counts. Once `make figures` has set up its Python
environment, every finished run draws the figures again; run with
`AE_FIGURE_DATA=` to leave them alone. To start over, delete `figures/measured/`;
`python3 ae/figure_data.py RESULTS_DIR...` and `make figures` draw them from the
results directories that you name.

The systems need two kernels. Measure `mmap` first, so that the only reboot between
the experiments leaves the unmodified kernel. A full evaluation is:

```bash
sudo vecmap-boot mmap           # reboots; log in again
ae/run.sh mmap && ae/run.sh mmap client-threads
sudo vecmap-boot vecmap         # reboots; log in again
ae/check.sh vecmap && ae/smoke.sh vecmap
for system in mmap-fl vecmap; do
  ae/run.sh $system && ae/run.sh $system client-threads && ae/run.sh $system adaptive-policy
done
ae/plot.sh
```

`sudo vecmap-boot` and `sudo vecmap-drop-caches` are the only commands that
need sudo; neither asks for a password. Use `tmux` or `screen` for long runs.
Only one person can measure at a time; `ae/run.sh` refuses to start twice.
Do not delete, truncate or replace the data files while the VecMap kernel runs. It
indexes them in a special way, by their path, and removing one can hang the machine.

The published numbers were measured on an AMD EPYC 9654 (96 cores, 192 threads)
with 750 GB DRAM and a RAID0 of two Samsung PCIe 5.0 NVMe SSDs, without swap.
Compare the speedup over `mmap`, not the absolute numbers. The paper's claims
are that VecMap is faster than `mmap` and `mmap-fl` at every point of Figures 11
to 13, and that in Figure 14 the adaptive policy keeps the cold-cache speedup
without the cost of `always` on a warm cache.

### What a run does

1. Checks the kernel, device, data and limits (`check.sh`), and that swap is off.
2. Drops the page cache. It stops if that fails.
3. Starts the workload in its own systemd scope with the CPU set and the
   `memory.high` limit of the paper, and checks from inside that both apply.
   Qdrant gets its limit after loading, as in the paper's runs.
4. Samples memory and disk reads once per second.
5. Writes `result.json` to `results/<system>/<workload>/<point>/`, next to the
   logs, `samples.csv` and `run_meta.txt`.

It stops only processes that it started. A failed run has no `result.json` and
is repeated the next time.

### Variation between runs

A single run of the short experiments can be off by a third. Graph-RW at 75 %
takes 9 to 13 s with `vecmap`, because now and then an iteration waits a few
seconds for its last pages. Compare medians of several runs before you read a
small difference as real. A new results directory keeps the runs apart:

```bash
for i in 1 2 3 4 5; do
  AE_RESULTS=$PWD/results-$i ae/run.sh vecmap graph-rw 75
done
```
