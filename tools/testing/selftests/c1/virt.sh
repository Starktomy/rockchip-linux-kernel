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
bash "$here/build-uapi.sh" "$src" "$out" "$v/c1-uapi"
flags=()
if grep -qx 'CONFIG_TIME_NS=y' "$out/.config"; then
    flags+=(-DC1_NS_ISOLATION)
fi
extras_spec=
udc_spec=
if grep -qx 'CONFIG_UID_SYS_STATS=y' "$out/.config"; then
    flags+=(-DC1_EXTRAS)
    # Keep the loopback controller out of both the board config and module bundle.
    mkdir "$v/udc"
    cp "$src/drivers/usb/gadget/udc/dummy_hcd.c" "$v/udc/"
    echo 'obj-m := dummy_hcd.o' > "$v/udc/Makefile"
    make -s -C "$src" O="$out" ARCH=arm64 LOCALVERSION= \
        CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-gnu-}" M="$v/udc" modules
    udc_spec="file /dummy_hcd.ko $v/udc/dummy_hcd.ko 0400 0 0"
    "${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" -O2 -Wall -Wextra -Werror -static \
        -iquote "$src/include/linux/netfilter" -iquote "$src/include/uapi/linux/usb" \
        "$here/android-extras.c" -o "$v/c1-extras"
    extras_spec="file /c1-extras $v/c1-extras 0755 0 0"
fi
map_spec=
radio_spec=
if grep -qx 'CONFIG_WLAN_VENDOR_QCWCN=y' "$out/.config"; then
    flags+=(-DC1_RADIO)
    "${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" -O2 -Wall -Wextra -Werror -static \
        "$here/radio.c" -o "$v/c1-radio"
    radio_spec="file /c1-radio $v/c1-radio 0755 0 0"
fi
if grep -qx 'CONFIG_XH2A_DRV=y' "$out/.config"; then
    flags+=(-DC1_XH2A)
fi
if grep -qx 'CONFIG_LGINPUT=y' "$out/.config"; then
    flags+=(-DC1_INPUT)
    "${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" -O2 -Wall -Wextra -Werror -static \
        "$here/input-map.c" -o "$v/c1-input-map"
    map_spec="file /c1-input-map $v/c1-input-map 0755 0 0"
fi
if grep -qx 'CONFIG_MYT_FS=y' "$out/.config"; then
    flags+=(-DC1_MYT_FS)
    if grep -qx 'kernel/fs/mytfs/mytfs.ko' "$out/modules.builtin"; then
        flags+=(-DC1_LAYER_PARAMS)
    fi
fi
"${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" "${flags[@]}" -O2 -Wall -Wextra -Werror -static \
    "$here/virt-init.c" -o "$v/init"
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
file /c1-uapi $v/c1-uapi 0755 0 0
file /disk $v/disk 0600 0 0
$map_spec
$radio_spec
$extras_spec
$udc_spec
SPEC
"$out/usr/gen_init_cpio" "$v/spec" | gzip -1 > "$v/ramfs.gz"
sha256sum "$out/arch/arm64/boot/Image" "$v/c1-uapi"
timeout 60 qemu-system-aarch64 -machine virt,virtualization=on,gic-version=3,accel=tcg \
    -cpu cortex-a76 -smp 2 -m 4096 -nodefaults -no-reboot -display none \
    -serial stdio -monitor none -nic none -kernel "$out/arch/arm64/boot/Image" \
    -initrd "$v/ramfs.gz" -append 'console=ttyAMA0 earlycon=pl011,0x9000000 rdinit=/init panic=1 cma=32M' \
    | tee "$v/console"
grep -q '^C1-VIRT-PASS' "$v/console"
if grep -Eq 'C1-FAIL|Kernel panic|BUG:|WARNING: CPU:|Oops:' "$v/console"; then
    exit 1
fi
