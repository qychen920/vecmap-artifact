#!/usr/bin/env bash
# Boot only a disposable VM. Never install a host kernel or reload a host module.
set -euo pipefail
KERNEL=${1:?usage: run_pf_probe_qemu.sh KERNEL_BUILD VMAP_MODULE OUTPUT_DIR}
MODULE=${2:?module path required}
OUTPUT=${3:?new output directory required}
SELF_DIR=$(cd -- "$(dirname -- "$0")" && pwd)
test -s "$KERNEL/arch/x86/boot/bzImage"
test -s "$KERNEL/drivers/block/virtio_blk.ko"
test "$(modinfo -F version "$MODULE")" = remote-gup-no-touch-v2-checked
mkdir "$OUTPUT"
ROOT="$OUTPUT/rootfs"
mkdir -p "$ROOT"/{bin,dev,proc,sys,data,tmp}
cp /usr/bin/busybox "$ROOT/bin/busybox"
gcc -O2 -Wall -Wextra -Werror -static "$SELF_DIR/pf_probe_remote_nofault.c" -o "$ROOT/selftest"
gcc -O2 -Wall -Wextra -Werror -static -pthread "$SELF_DIR/vpf_request_checks.c" -o "$ROOT/vpf_request_checks"
cp "$MODULE" "$ROOT/vmapk_driver.ko"
cp "$KERNEL/drivers/block/virtio_blk.ko" "$ROOT/virtio_blk.ko"
touch "$ROOT/.vmap-probe-isolated-vm"
cat > "$ROOT/init" <<'GUEST'
#!/bin/busybox sh
/bin/busybox --install -s /bin
export PATH=/bin
set -eu
trap 'rc=$?; echo QEMU_GUEST_EXIT=$rc; sync; poweroff -f' EXIT
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t tracefs tracefs /sys/kernel/tracing
insmod /virtio_blk.ko
mount -t ext4 /dev/vda /data
insmod /vmapk_driver.ko
echo GUEST_KERNEL=$(uname -r)
echo GUEST_MODULE_VERSION=$(cat /sys/module/vmapk_driver/version)
echo GUEST_DEFAULT_NO_MARK=$(cat /sys/module/vmapk_driver/parameters/pf_probe_no_mark_accessed)
test "$(cat /sys/module/vmapk_driver/parameters/pf_probe_no_mark_accessed)" = N
/selftest
# The ae/admin udev rule gives the node to one group; do the same by hand.
chown 0:65534 /dev/mybdev
chmod 0660 /dev/mybdev
mkdir -p /data/user
chown 65534:65534 /data/user
/vpf_request_checks
rmmod vmapk_driver
GUEST
chmod +x "$ROOT/init"
(cd "$ROOT" && find . -print0 | cpio --null -o -H newc 2> "$OUTPUT/cpio.log" | gzip -1 > "$OUTPUT/initramfs.cpio.gz")
truncate -s 128M "$OUTPUT/test.ext4"
mkfs.ext4 -q -F "$OUTPUT/test.ext4"
set +e
timeout 180 qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -m 2048 \
    -kernel "$KERNEL/arch/x86/boot/bzImage" -initrd "$OUTPUT/initramfs.cpio.gz" \
    -append 'console=ttyS0 rdinit=/init panic=1 loglevel=4 nokaslr' \
    -display none -serial stdio -monitor none -nic none -no-reboot \
    -drive "file=$OUTPUT/test.ext4,format=raw,if=virtio" > "$OUTPUT/serial.log" 2>&1
rc=$?
set -e
printf '%s\n' "$rc" > "$OUTPUT/qemu.exit"
test "$rc" = 0
grep -q '^PF_PROBE_SELFTEST_PASS' "$OUTPUT/serial.log"
grep -q '^VPF_REQUEST_CHECKS_PASS' "$OUTPUT/serial.log"
grep -q '^QEMU_GUEST_EXIT=0' "$OUTPUT/serial.log"
if grep -E 'BUG:|WARNING:|Kernel panic|KASAN:|Oops:' "$OUTPUT/serial.log"; then
    echo 'Guest reported a kernel fault/warning' >&2
    exit 1
fi
printf 'QEMU driver validation PASS. Evidence: %s/serial.log\n' "$OUTPUT"
