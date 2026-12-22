#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Build the same static device ABI test for the board and guest.
set -euo pipefail
test "$#" -eq 3 || { echo "usage: $0 SOURCE_DIR O_DIR OUTPUT" >&2; exit 2; }
src=$(realpath "$1")
out=$(realpath "$2")
here=$(dirname "$(realpath "$0")")
flags=()
if grep -qx 'CONFIG_LGINPUT=y' "$out/.config"; then
    flags+=(-DC1_INPUT "$here/input.c")
fi
if grep -qx 'CONFIG_ION_SYSTEM_HEAP=y' "$out/.config"; then
    flags+=(-DC1_ION -iquote "$src/include/uapi/linux")
fi
if grep -qx 'CONFIG_NO_GKI=y' "$out/.config" &&
   grep -qx 'kernel/drivers/dma-buf/heaps/rk_cma_heap.ko' "$out/modules.builtin"; then
    flags+=(-DC1_RK_PHYS -iquote "$src/include/uapi/linux")
fi
"${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" "${flags[@]}" -O2 -Wall -Wextra -Werror -static \
    -I"$src/drivers/staging/android/uapi" "$here/c1-uapi.c" -o "$3"
