# C1 / RK3588 Android container kernel lab

Base: Rockchip develop-6.1, Linux 6.1.141,
`b4ef083dc0c3608e744deabb43dc6b781aadbe6e`. This is a reproducible
code baseline, not an assertion about an exact vendor checkout. The next
two upstream commits touch only a binding document. Those three source
trees cannot be distinguished by their compiled code alone.

Build on a Linux host with an arm64 GCC cross toolchain and static libc,
normal kernel build dependencies, QEMU system arm64, e2fsprogs, gzip and
checkpolicy. Run from the top of the kernel checkout:

```sh
export ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
out="$PWD/../out-c1"
make O="$out" LOCALVERSION= c1_myt_defconfig
make O="$out" LOCALVERSION= -j8 Image modules
bash tools/testing/selftests/c1/virt.sh "$PWD" "$out"
bash tools/testing/selftests/c1/ns-virt.sh "$out"
```

Use a new output directory. The full profile is `6.1.141-c1ns2`.
The older `c1_myt_lab_defconfig` and `c1_myt_ns_defconfig` are
intermediate profiles, not the integration target. Both VMs use disposable
initramfs files without a network interface or host device passthrough.

- `C1-VIRT-PASS`: Binder 1–36, ashmem, six DMA heaps, handle-free ION,
  page recycling, loop, device mapper, ext4 and two layered mount profiles.
  The optional MYT_FS profile uses the legacy directory mount name `erofs`
  and its internal xattr namespace. It excludes standard block EROFS;
  ordinary OverlayFS keeps its own configuration. Standard permissions,
  filesystem statistics and timestamps apply. Vendor-specific metadata
  overrides are not supported.
- `C1-NS61-PASS`: concurrent SELinux namespaces, duplicate mounts,
  parent constraints, descriptor passing, policy reload, limits and reuse.
  Optional: set `C1_TEST_POLICY` to a local binary policy smaller than
  1 MiB to test loading inside an additional enforcing guest namespace.
  No Android policy or firmware is included. A successful load does not
  establish Android boot or complete policy coverage.

The namespace code is an experimental port of Stephen Smalley's
[selinuxfs-unshare tree](https://github.com/stephensmalley/selinux-kernel/tree/1d9c9c83eb15443d8c4d8f91baa97fb25666c6c2/security/selinux),
a fork of SELinuxProject/selinux-kernel. It keeps explicit unshare rather
than changing all PID namespace creation. A trusted launcher must enter a
private mount namespace, request the new state in the target task before
exec, and arrange a new selinuxfs mount for that state. Abort on errors;
never fall back to loading guest policy into host selinuxfs. The tests
use synthetic policies only inside QEMU. The kernel accepts policy format
up to 35; the test policies use 33.

These tests do not exercise the RK3588 hardware, Mali firmware, MPP, TEE,
board boot chain, or Android boot. Image is not a flashable boot image.
