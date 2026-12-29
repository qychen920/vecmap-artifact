# vmapk_driver

The kernel module behind `/dev/mybdev`. `libvmap.a` uses it to submit vector
page faults and to ask whether pages are present. It uses functions that the
VecMap changes add to `mm/`, so it does not build in a stock kernel.

`CONFIG_VECMAP=m` builds it with the kernel; see the README of the artifact.
`make modules_install` installs it, and `sudo modprobe vmapk_driver` loads it.

## Access

The device node belongs to root with mode 0600. `ae/admin/setup.sh` opens it to
the group `vecmap-ae` with a udev rule, so that reviewers need no root.

The original evaluation build trusted every request, because only root used it.
Version `remote-gup-no-touch-v2-checked` validates requests:

- at most 256 addresses per vector page fault;
- the module takes the mmap lock and looks up the mapping of every address
  itself; it skips addresses that have no readable, file-backed mapping with
  batch-fault support, and addresses beyond the end of the file;
- a thread uses only controller state that it allocated itself;
- repeated initialization is harmless, and a failed allocation returns an error;
- printing the kernel profiler needs `CAP_SYS_ADMIN`.

The fault path is otherwise the one evaluated in the paper. In a virtual
machine, a 256-address vector page fault and a 256-address presence check took
the same time with both versions, within 2 %. We have not repeated the paper's
runs with the checked version.

## Remaining limits

Give access to trusted accounts on a dedicated machine only. The checks prevent
mistakes, not attacks:

- The per-thread state is not freed when a thread exits, because the kernel has
  no hook for it. It leaks until reboot.
- A child inherits its parent's state pointer and keeps it until its first call
  to the module. A fault before that updates the parent's profiler tables
  without a lock.
- The batch path can hold a folio lock while it waits for the file's
  invalidation lock. Truncating a file while it is accessed can deadlock.
- One page-cache lookup in the kernel patch does not check for an error pointer
  when memory is exhausted.

## Tests

In the artifact, `runtime/vmap-ul/tests/run_pf_probe_qemu.sh KERNEL_BUILD MODULE OUT_DIR` boots the kernel in a
virtual machine, loads the module there and runs two programs:
`pf_probe_remote_nofault` (presence checks) and `vpf_request_checks` (rejected
requests, full and mixed batches, threads, fork, truncated files; as an
unprivileged user).
