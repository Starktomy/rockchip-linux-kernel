#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Disposable, isolated reference VM only. Policy fixtures never leave its initrd.
set -euo pipefail
test "$#" -eq 1 || { echo "usage: $0 KERNEL_O_DIR" >&2; exit 2; }
out=$(realpath "$1")
here=$(dirname "$(realpath "$0")")
v=$(mktemp -d)
trap 'rm -rf -- "$v"' EXIT
grep -qx CONFIG_SECURITY_SELINUX_NS=y "$out/.config"
flags=()
if grep -qx CONFIG_SECURITY_SELINUX_POLICYDB_33=y "$out/.config"; then
    flags+=(-DC1_POLICY33)
fi
pass=C1-NS-REFERENCE-PASS
cpus=1
if grep -q '^6\.1\.141' "$out/include/config/kernel.release"; then
    flags+=(-DC1_NS61 "$here/binder.c")
    if grep -qx CONFIG_SECURITY_SELINUX_PIDNS=y "$out/.config"; then
        flags+=(-DC1_PIDNS)
    fi
    pass=C1-NS61-PASS
    cpus=2
fi
"${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" "${flags[@]}" -O2 -Wall -Wextra -Werror -static \
    "$here/ns-init.c" -o "$v/init"
"$out/scripts/selinux/mdp/mdp" "$v/default.conf" "$v/contexts"
# Start from the kernel's single-type test policy. Remove one permission per
# policy so the parent limitation and the two independent denials are observable.
sed -i '/^policycap /d' "$v/default.conf"
policies=(parent:file:unlink a:file:setattr b:dir:add_name)
if grep -qx CONFIG_SECURITY_SELINUX_PIDNS=y "$out/.config"; then
    policies+=(deny:security:unshare)
fi
for spec in "${policies[@]}"; do
    IFS=: read -r id cls perm <<< "$spec"
    sed "s/^allow base_t base_t:$cls \\*;/allow base_t base_t:$cls ~{ $perm };/" \
        "$v/default.conf" > "$v/$id.conf"
    grep -Fqx "allow base_t base_t:$cls ~{ $perm };" "$v/$id.conf"
    checkpolicy -c 33 -o "$v/$id.bin" "$v/$id.conf"
done
cat > "$v/spec" <<SPEC
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
dir /sys 0755 0 0
dir /proc 0755 0 0
dir /ns-virt-only 0700 0 0
file /init $v/init 0755 0 0
file /target $v/contexts 0644 0 0
file /parent.bin $v/parent.bin 0400 0 0
file /a.bin $v/a.bin 0400 0 0
file /b.bin $v/b.bin 0400 0 0
SPEC
if [[ -f $v/deny.bin ]]; then
    echo "file /deny.bin $v/deny.bin 0400 0 0" >> "$v/spec"
elif [[ $pass == C1-NS61-PASS ]]; then
    "${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" -O2 -Wall -Wextra -Werror -static \
        "$here/c1-preinit.c" -o "$v/c1-preinit"
    echo "file /c1-preinit $v/c1-preinit 0755 0 0" >> "$v/spec"
fi
if [[ -n ${C1_TEST_POLICY:-} ]]; then
    test "$pass" = C1-NS61-PASS
    cp -- "$C1_TEST_POLICY" "$v/guest.bin"
    sha256sum "$v/guest.bin"
    echo "file /guest.bin $v/guest.bin 0400 0 0" >> "$v/spec"
fi
"$out/usr/gen_init_cpio" "$v/spec" | gzip -1 > "$v/ramfs.gz"
sha256sum "$out/arch/arm64/boot/Image"
timeout 60 qemu-system-aarch64 -machine virt,virtualization=on,gic-version=3,accel=tcg \
    -cpu cortex-a76 -smp "$cpus" -m 768 -nodefaults -no-reboot -display none \
    -serial stdio -monitor none -nic none -kernel "$out/arch/arm64/boot/Image" \
    -initrd "$v/ramfs.gz" -append 'console=ttyAMA0 earlycon=pl011,0x9000000 rdinit=/init panic=1 enforcing=1' \
    | tee "$v/console"
grep -q "^$pass" "$v/console"
if [[ -n ${C1_TEST_POLICY:-} ]]; then
    grep -q '^NS-OK supplied binary policy loaded' "$v/console"
elif [[ $pass == C1-NS61-PASS ]]; then
    grep -Fq 'NS-OK binder1 + binder4:' "$v/console"
fi
if grep -Eq 'NS-FAIL|Kernel panic|BUG:|WARNING: CPU:|Oops:|undelivered TRANSACTION_COMPLETE' "$v/console"; then
    exit 1
fi
