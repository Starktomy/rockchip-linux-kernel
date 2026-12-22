#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Diskless functional test of the same Image. No host device passthrough.
set -euo pipefail
test "$#" -eq 2 || { echo "usage: $0 SOURCE_DIR O_DIR" >&2; exit 2; }
src=$(realpath "$1")
out=$(realpath "$2")
here=$(dirname "$(realpath "$0")")
v=$(mktemp -d)
trap 'rm -rf -- "$v"' EXIT
flags=()
if grep -qx 'CONFIG_ION_SYSTEM_HEAP=y' "$out/.config"; then
    flags+=(-DC1_ION -iquote "$src/include/uapi/linux")
fi
if grep -qx 'CONFIG_MYT_FS=y' "$out/.config"; then
    flags+=(-DC1_MYT_FS)
fi
"${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" "${flags[@]}" -O2 -Wall -Wextra -Werror -static \
    -I"$src/drivers/staging/android/uapi" "$here/virt-init.c" -o "$v/init"
truncate -s 16M "$v/disk"
mke2fs -q -t ext4 -b 4096 -O ^orphan_file -F "$v/disk"
cat > "$v/spec" <<SPEC
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
dir /sys 0755 0 0
dir /proc 0755 0 0
dir /mnt 0755 0 0
dir /c1-virt-only 0700 0 0
file /init $v/init 0755 0 0
file /disk $v/disk 0600 0 0
SPEC
"$out/usr/gen_init_cpio" "$v/spec" | gzip -1 > "$v/ramfs.gz"
sha256sum "$out/arch/arm64/boot/Image"
timeout 60 qemu-system-aarch64 -machine virt,virtualization=on,gic-version=3,accel=tcg \
    -cpu cortex-a76 -smp 2 -m 4096 -nodefaults -no-reboot -display none \
    -serial stdio -monitor none -nic none -kernel "$out/arch/arm64/boot/Image" \
    -initrd "$v/ramfs.gz" -append 'console=ttyAMA0 earlycon=pl011,0x9000000 rdinit=/init panic=1 cma=32M' \
    | tee "$v/console"
grep -q '^C1-VIRT-PASS' "$v/console"
if grep -Eq 'C1-FAIL|Kernel panic|BUG:|WARNING: CPU:|Oops:' "$v/console"; then
    exit 1
fi
