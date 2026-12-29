#!/bin/bash
# One-time setup by the machine's owner, as root. Afterwards the members of the
# group vecmap-ae can run every experiment without root.
#
#   sudo ae/admin/setup.sh install [USER ...]    USERs are added to the group
#   sudo ae/admin/setup.sh remove                undo everything but the group
#
# Before it: install both kernels, and build the module (it is part of the
# VecMap kernel if CONFIG_VECMAP=m; otherwise run `make module` on that kernel).
# The script creates no accounts, sets no passwords and does not reboot.
#
# What it installs:
#   /usr/local/sbin/vecmap-{drop-caches,boot}   the only two sudo commands
#   /etc/sudoers.d/vecmap-ae                    allows the group those two
#   /etc/udev/rules.d/70-vecmap-ae.rules        group access to /dev/mybdev
#   /etc/systemd/system/user@.service.d/50-vecmap-ae.conf   cgroup delegation
#   /etc/systemd/system/vecmap-ae.service       swap off, and on the patched
#                                               kernel load the driver, at boot
#   /etc/vecmap-ae/                             kernel names and the driver
set -euo pipefail
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
GROUP=vecmap-ae
CONF=/etc/vecmap-ae
SUDOERS=/etc/sudoers.d/vecmap-ae
UDEV=/etc/udev/rules.d/70-vecmap-ae.rules
DELEGATE=/etc/systemd/system/user@.service.d/50-vecmap-ae.conf
UNIT=/etc/systemd/system/vecmap-ae.service
KERNEL_MMAP=${KERNEL_MMAP:-6.15.0-rc7}
KERNEL_VECMAP=${KERNEL_VECMAP:-6.15.0-rc7+}

die() { echo "error: $*" >&2; exit 1; }
[[ $EUID -eq 0 ]] || die "run this as root"

remove() {
  systemctl disable vecmap-ae.service 2>/dev/null || true
  rm -f "$SUDOERS" "$UDEV" "$DELEGATE" "$UNIT" /usr/local/sbin/vecmap-drop-caches /usr/local/sbin/vecmap-boot
  rm -f "$CONF/kernels" "$CONF/start" "$CONF/vmapk_driver.ko"
  rmdir "$CONF" 2>/dev/null || true
  systemctl daemon-reload
  udevadm control --reload
}

install_files() {
  local driver user
  for kernel in "$KERNEL_MMAP" "$KERNEL_VECMAP"; do
    [[ $kernel =~ ^[A-Za-z0-9._+-]+$ ]] || die "bad kernel name '$kernel'"
    [[ -e /boot/vmlinuz-$kernel ]] || die "kernel $kernel is not installed"
  done
  # The module of the installed kernel, or the one built by `make module`.
  driver=$(modinfo -k "$KERNEL_VECMAP" -F filename vmapk_driver 2>/dev/null) || driver=$ROOT/build/module/vmapk_driver.ko
  [[ -f $driver ]] || die "no vmapk_driver for $KERNEL_VECMAP; set CONFIG_VECMAP=m in the kernel or run make module on it"
  [[ $(modinfo -F vermagic "$driver") == "$KERNEL_VECMAP "* ]] || die "$driver was built for another kernel"
  [[ $(modinfo -F version "$driver") == *-checked ]] || die "$driver is an old build without request checks"
  for user in "$@"; do id "$user" >/dev/null || die "no such user: $user"; done

  getent group "$GROUP" >/dev/null || groupadd --system "$GROUP"
  for user in "$@"; do usermod -aG "$GROUP" "$user"; done

  install -d -m 755 "$CONF"
  install -m 644 "$driver" "$CONF/vmapk_driver.ko"
  printf 'KERNEL_MMAP=%s\nKERNEL_VECMAP=%s\n' "$KERNEL_MMAP" "$KERNEL_VECMAP" > "$CONF/kernels"
  chmod 644 "$CONF/kernels"
  install -m 755 "$HERE/vecmap-drop-caches" "$HERE/vecmap-boot" /usr/local/sbin/

  # "" and the fixed arguments: sudo refuses any other argument.
  cat > "$SUDOERS.tmp" <<CONFIG
%$GROUP ALL=(root) NOPASSWD: /usr/local/sbin/vecmap-drop-caches "", /usr/local/sbin/vecmap-boot mmap, /usr/local/sbin/vecmap-boot vecmap
CONFIG
  chmod 440 "$SUDOERS.tmp"
  visudo -cqf "$SUDOERS.tmp" || { rm -f "$SUDOERS.tmp"; die "the sudoers rule is invalid"; }
  mv "$SUDOERS.tmp" "$SUDOERS"

  echo "KERNEL==\"mybdev\", GROUP=\"$GROUP\", MODE=\"0660\"" > "$UDEV"

  install -d "$(dirname "$DELEGATE")"
  printf '[Service]\nDelegate=cpu cpuset io memory pids\n' > "$DELEGATE"

  cat > "$CONF/start" <<'CONFIG'
#!/bin/sh
# Prepare the machine for the VecMap experiments after boot.
set -e
. /etc/vecmap-ae/kernels
running=$(uname -r)
case "$running" in
  "$KERNEL_MMAP"|"$KERNEL_VECMAP") ;;
  *) exit 0 ;;                    # another kernel: leave the machine alone
esac
swapoff -a
if [ "$running" = "$KERNEL_VECMAP" ] && [ ! -d /sys/module/vmapk_driver ]; then
  insmod /etc/vecmap-ae/vmapk_driver.ko
fi
CONFIG
  chmod 755 "$CONF/start"
  cat > "$UNIT" <<'CONFIG'
[Unit]
Description=Prepare the machine for the VecMap artifact evaluation
After=swap.target local-fs.target systemd-udevd.service

[Service]
Type=oneshot
ExecStart=/etc/vecmap-ae/start
RemainAfterExit=yes

[Install]
WantedBy=multi-user.target
CONFIG

  udevadm control --reload
  systemctl daemon-reload
  systemctl enable vecmap-ae.service
  echo "Installed. Users must log in again. It takes effect fully after 'vecmap-boot vecmap' or 'vecmap-boot mmap'."
  echo "Give the group $GROUP read access to the datasets, and write access to the LiveGraph and Qdrant stores"
  echo "and to a directory figures/measured in this repository."
}

case "${1:-}" in
  install) shift; install_files "$@" ;;
  remove) remove ;;
  *) sed -n '2,20p' "$0"; exit 2 ;;
esac
