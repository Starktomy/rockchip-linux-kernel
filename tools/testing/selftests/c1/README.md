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

Use a new output directory. The full profile is `6.1.141-c1ns4`.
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
  overrides are not supported. The full profile also checks independent
  mytfs settings, hard links and whiteouts, both software radios via
  Generic Netlink, the XH2A no-card ABI, private read-only mounts and
  time namespace creation without altering the realtime clock.
  The layered tests also compare lower priority, option conflicts, inode
  and xattr retention and opaque-directory persistence across remounts.
  c1ns4 tests quota2 with loopback UDP and NFLOG, per-PID-namespace UID
  accounting and USB configfs. The script builds a temporary dummy_hcd
  module against this output tree, disables g_serial only inside the VM,
  and checks three AOA v2 enumeration and audio-mode control cycles.
  dummy_hcd lacks isochronous endpoints: each composite bind intentionally
  fails with -ENODEV before the accessory-only retry. The test verifies
  the PCM state rolls back. It does not test audio streaming or board USB.
- `C1-NS61-PASS`: concurrent SELinux namespaces, duplicate mounts,
  parent constraints, descriptor passing, policy reload, limits and reuse.
  The full profile tests clone and unshare followed by fork. It runs
  a stand-in /init directly, checks a policy load before the host has
  loaded one, parent denial of security:unshare, quota exhaustion, ordinary
  descendant inheritance, and the first private mount across two execs.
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
length overflow case. The input probe requires a fresh 720x1280 profile;
it reads only capability metadata on the board. Only the diskless VM
exercises control writes and reads synthetic events. Do not use the VM init
as the board probe.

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

The comparison requires identical test binaries and all 17 common success
markers. ION initial zeroing is reported separately for each mask and
cache mode. Only the Boolean result is logged. The candidate must always
return zeroed pages even if a stock allocation did not.

## Optional C1 input devices

The full profile registers 30 named touchscreen/keypad pairs. The VM tests
two contacts, movement, release, all five navigation keys, dimensions,
invalid batches, isolation and final writer cleanup. It also checks mapping
at indices 0, 15 and 29 and failure on an invalid or missing controller.

Build a host-side mapper for the new driver:

~~~sh
aarch64-linux-gnu-gcc -O2 -Wall -Wextra -Werror -static \
    tools/testing/selftests/c1/input-map.c -o "$out/c1-input-map"
~~~

On the target host run `c1-input-map 0` (index 0..29). It prints three
Docker argv entries, one per line. Check exit status before using the
output. Reserve the index for one instance for its entire lifetime. The
mapper checks parentage and character device numbers; it does not allocate
indices. Do not expose a host input directory, wildcard device rules or
privileged mode. Keep the virtual devices off desktop seats. The stock
kernel's single controller is not supported by this mapper.

This is an optional path for a runtime explicitly using LG input. A stock
C1 Q14 V3 container exposed only event0 (pmic_pwrkey) in our test; keep the
stock profile separate. The input controller protocol is not the player's
network control protocol. See [ABI notes](COMPATIBILITY.zh-CN.md).

## Read-only software radio test

For a board with both default virtual radios in the initial network
namespace, build and run the same radio probe used by virt.sh:

~~~sh
"${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" -O2 -Wall -Wextra -Werror -static \
    tools/testing/selftests/c1/radio.c -o "$out/c1-radio"
~~~

Run only c1-radio on the board. It looks up the CNSS_PCI family, dumps
the two radios and checks sysfs. It does not bring up an interface or
transmit frames. The XH2A test is VM-only and covers **no-card** behavior.
The inventory implementation never binds or grants hardware access.

## Board-only DMA import test

Run `sudo python3 -ISB media-import.py` on a C1 with 64-bit Python,
4 KiB pages, CSF UK 1.18 and MPP. For each of the six DMA heaps the test
writes a private 283-page buffer, holds DRM PRIME imports on all render
nodes, imports it into both MPP clients and Mali, releases the imports,
and checks the entire buffer on a fresh CPU mapping. It does not log
addresses or buffer contents. Mali frees the pending UMM cookie before
GPU mapping. No rendering, scanout, NPU or codec work is submitted.
QEMU cannot establish hardware support for these operations.

## SELinux namespace setup

The namespace code is an experimental port of Stephen Smalley's
[selinuxfs-unshare tree](https://github.com/stephensmalley/selinux-kernel/tree/1d9c9c83eb15443d8c4d8f91baa97fb25666c6c2/security/selinux),
a fork of SELinuxProject/selinux-kernel. The C1 profile opts into
CONFIG_SECURITY_SELINUX_PIDNS. With CLONE_NEWPID, clone gives the child
a private policy before it runs. In c1ns4 unshare switches the calling
task immediately, before fork; use a dedicated launcher process. Its
children inherit that state, and it retains the policy after PID 1 exits.
These rules also affect non-Android containers. Quota or permission failure
aborts creation. Joining an existing namespace with setns does not switch
policy. Do not assume an external docker exec process has the credentials
of a guest descendant.

Use the original /init entrypoint, a private mount namespace and procfs.
Do not pass the host selinuxfs through. Android must mount its own
selinuxfs, load policy and switch to enforcing. Check this after boot:
fresh child state alone is not enforcement. Parent restrictions still
apply. Only the initial selinuxfs exposes quota controls and the unshare file.
Reading unshare returns EINVAL in c1ns4. The C1 profile
sets CONFIG_SECURITY_SELINUX_POLICYDB_33, limiting both policyvers and
accepted policy formats to 33; the underlying port supports up to 35.

## Reference entrypoint for the explicit unshare ABI

Only for profiles with CONFIG_SECURITY_SELINUX_NS **without**
CONFIG_SECURITY_SELINUX_PIDNS (e.g. c1ns2). The wrapper intentionally
rejects an already unshared state. Do not prepend it on c1ns3 or c1ns4.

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

The VM tests do not exercise the RK3588 hardware, Mali firmware, MPP, TEE,
board boot chain, or Android boot. Image is not a flashable boot image.
