# C1 / RK3588 Android container kernel lab

[中文：内核接口来源与 Android 兼容对象](COMPATIBILITY.zh-CN.md)

Develop and test C1 changes on `c1/myt-6.1.141`. The dated and
`-selinuxns` branches are historical snapshots.

Base: Rockchip develop-6.1, Linux 6.1.141,
`b4ef083dc0c3608e744deabb43dc6b781aadbe6e`. This is a reproducible
code baseline, not an assertion about an exact vendor checkout. The next
two upstream commits touch only a binding document. Those three source
trees cannot be distinguished by their compiled code alone.

Build on a Linux host with an arm64 GCC cross toolchain and static libc
(glibc 2.36+ for the new mount API),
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
  The full profile links Rockchip's rk_system_heap and rk_cma_heap. The
  device test checks 283-page buffers, nonzero mapping offsets and bounds,
  and checks the CMA query with same-heap and foreign FDs under NO_GKI.
  The optional MYT_FS profile uses the legacy directory mount name `erofs`
  and its internal xattr namespace. It excludes standard block EROFS;
  ordinary OverlayFS keeps its own configuration. Standard permissions,
  filesystem statistics and timestamps apply. Vendor-specific metadata
  overrides are not supported.
- `C1-NS61-PASS`: concurrent SELinux namespaces, duplicate mounts,
  parent constraints, descriptor passing, policy reload, limits and reuse.
  A second test creates real PID and mount namespaces, starts the wrapper
  below, and checks the first mount and two execs with a stand-in for init.
  With only the host slot available, the wrapper must stop before init.
  Under the synthetic enforcing policy, the second stage registers separate
  context managers on binder1 and binder4. A separate process checks that
  duplicate registrations return EBUSY, then calls each manager. The test
  validates sender PID translation, transferred file identity, denied chmod
  through that descriptor, reply data and transaction completion.
  Optional: set `C1_TEST_POLICY` to a local binary policy smaller than
  1 MiB to test loading in the first stage instead of running the synthetic
  second stage and Binder checks.
  No Android policy or firmware is included. A successful load does not
  establish Android boot or complete policy coverage.

## Compare against a running C1

Build the standalone device test using the same compiler and full profile
as virt.sh. It uses its own buffers and opens Binder devices only to query
their version and device numbers. It has no mount, shutdown, module loading
or policy operations. Only the VM checks exact pool deltas and the ION
length overflow case. Do not use the VM init as the board probe.

~~~sh
bash tools/testing/selftests/c1/build-uapi.sh "$PWD" "$out" "$out/c1-uapi"
bash tools/testing/selftests/c1/virt.sh "$PWD" "$out" >"$out/virt.log" 2>&1
~~~

Copy only c1-uapi to the test board. In a private directory on the board:

~~~sh
sha256sum ./c1-uapi >stock-uapi.log
sudo ./c1-uapi >>stock-uapi.log
~~~

Copy stock-uapi.log back and compare it with the guest log:

~~~sh
python3 tools/testing/selftests/c1/compare-uapi.py stock-uapi.log "$out/virt.log"
~~~

The comparison requires identical test binaries and all 16 common success
markers. ION initial zeroing is reported separately for each mask and
cache mode. Only the Boolean result is logged. The candidate must always
return zeroed pages even if a stock allocation did not.

The namespace code is an experimental port of Stephen Smalley's
[selinuxfs-unshare tree](https://github.com/stephensmalley/selinux-kernel/tree/1d9c9c83eb15443d8c4d8f91baa97fb25666c6c2/security/selinux),
a fork of SELinuxProject/selinux-kernel. It keeps explicit unshare rather
than changing all PID namespace creation. A trusted launcher must enter a
private mount namespace, request the new state in the target task before
exec, and arrange a new selinuxfs mount for that state. Abort on errors;
never fall back to loading guest policy into host selinuxfs. The kernel
accepts policy format up to 35; the synthetic test policies use 33.

## Reference entrypoint for the explicit unshare ABI

Build a static binary outside the source tree:

```sh
"${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" -O2 -Wall -Wextra -Werror -static \
    tools/testing/selftests/c1/c1-preinit.c -o "$out/c1-preinit"
```

For this kernel only, bind the trusted executable read-only at
`/c1-preinit` in a container with its own PID namespace and procfs.
Prepend `/c1-preinit` to the image's complete `Entrypoint` array starting
with `/init`; preserve all arguments and the instance's `Cmd`. Do not use
Docker's `--init` or a separate OCI hook: the caller's credentials must
survive exec into Android PID 1.

The wrapper requires uid 0, mount privileges, the new mount API and host
policy permission to unshare. It blocks outward mount propagation, uses
detached selinuxfs mounts to check distinct parent and child devices and
sets enforcing only on the child. It closes both mounts before exec.
No writable host selinuxfs bind or guest policy is needed by the wrapper.
Exit 125 means setup failed; 126 means exec failed. Once exec succeeds,
the actual init must mount selinuxfs and load its policy. The runtime
must still verify enforcement and service readiness after boot.

These tests do not exercise the RK3588 hardware, Mali firmware, MPP, TEE,
board boot chain, or Android boot. Image is not a flashable boot image.
