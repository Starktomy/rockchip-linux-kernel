// SPDX-License-Identifier: GPL-2.0
/* Static PID 1 for a diskless QEMU virt smoke test. Not for installation. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/android/binder.h>
#include <linux/dm-ioctl.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/loop.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ashmem.h"

#define REQUIRE(expr) do { if (!(expr)) { \
	printf("C1-FAIL line %d: %s errno=%d\n", __LINE__, #expr, errno); \
	reboot(RB_POWER_OFF); _exit(1); } } while (0)

static int opened(const char *path, int flags)
{
	int fd = open(path, flags | O_CLOEXEC, 0600);

	if (fd < 0)
		perror(path);
	REQUIRE(fd >= 0);
	return fd;
}

static void test_binder(void)
{
	dev_t ids[36];

	for (int i = 0; i < 36; i++) {
		char path[48];
		struct stat st;
		struct binder_version version = {0};
		snprintf(path, sizeof(path), "/dev/binder%d", i + 1);
		int fd = opened(path, O_RDWR);

		REQUIRE(ioctl(fd, BINDER_VERSION, &version) == 0);
		REQUIRE(version.protocol_version == 8);
		REQUIRE(!fstat(fd, &st) && S_ISCHR(st.st_mode));
		for (int j = 0; j < i; j++)
			REQUIRE(st.st_rdev != ids[j]);
		ids[i] = st.st_rdev;
		close(fd);
	}
	puts("C1-OK binder: 36 distinct devices, protocol 8");
}

static void test_buffer(const char *path, int dma)
{
	int fd = opened(path, dma ? O_RDONLY : O_RDWR);

	if (dma) {
		struct dma_heap_allocation_data a = {
			.len = 4096, .fd_flags = O_RDWR | O_CLOEXEC,
		};

		REQUIRE(!ioctl(fd, DMA_HEAP_IOCTL_ALLOC, &a));
		close(fd);
		fd = a.fd;
	} else {
		REQUIRE(!ioctl(fd, ASHMEM_SET_SIZE, 4096UL));
		REQUIRE(ioctl(fd, ASHMEM_GET_SIZE) == 4096);
	}
	for (int pass = 0; pass < 2; pass++) {
		struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW};
		unsigned char *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		REQUIRE(p != MAP_FAILED);
		if (dma)
			REQUIRE(!ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync));
		for (int i = 0; i < 4096; i++) {
			REQUIRE(p[i] == (pass ? (i & 255) : 0));
			if (!pass)
				p[i] = i & 255;
		}
		sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
		if (dma)
			REQUIRE(!ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync));
		REQUIRE(!munmap(p, 4096));
	}
	close(fd);
	printf("C1-OK %s: 4096 bytes zero/write/remap/read\n", path);
}

#ifdef C1_ION
#include "ion.h"

static long pool_kb(void)
{
	char buf[32] = {0};
	int fd = opened("/sys/kernel/dma_heap/total_pools_kb", O_RDONLY);

	REQUIRE(read(fd, buf, sizeof(buf) - 1) > 0);
	close(fd);
	return strtol(buf, NULL, 10);
}

static void ion_buffers(void)
{
	struct ion_heap_data heaps[2] = {0};
	struct ion_heap_query q = {0};
	int ctl = opened("/dev/ion", O_RDWR);
	struct ion_allocation_data req = {.len = 4096, .heap_id_mask = 4};

	REQUIRE(!ioctl(ctl, ION_IOC_HEAP_QUERY, &q) && q.cnt == 2);
	q.heaps = (unsigned long)heaps;
	REQUIRE(!ioctl(ctl, ION_IOC_HEAP_QUERY, &q) && q.cnt == 2);
	REQUIRE(heaps[0].heap_id == 1 && heaps[0].type == 1 &&
		!strcmp(heaps[0].name, "ion_system_contig_heap"));
	REQUIRE(!heaps[1].heap_id && !heaps[1].type &&
		!strcmp(heaps[1].name, "ion_system_heap"));
	q.reserved0 = 1;
	REQUIRE(ioctl(ctl, ION_IOC_HEAP_QUERY, &q) == -1 && errno == EINVAL);
	REQUIRE(ioctl(ctl, ION_IOC_ALLOC, &req) == -1 && errno == ENODEV);
	req.heap_id_mask = 1;
	req.len = ~0ULL;
	REQUIRE(ioctl(ctl, ION_IOC_ALLOC, &req) == -1 && errno == EINVAL);
	long before = pool_kb();
	for (int mask = 1; mask <= 3; mask++) {
		for (int flags = 0; flags < 2; flags++) {
			req = (struct ion_allocation_data){
				.len = 8193, .flags = flags, .heap_id_mask = mask,
			};
			REQUIRE(!ioctl(ctl, ION_IOC_ALLOC, &req));
			int fd = req.fd;
			REQUIRE(fcntl(fd, F_GETFD) == FD_CLOEXEC);
			REQUIRE(lseek(fd, 0, SEEK_END) == 12288);
			for (int pass = 0; pass < 2; pass++) {
				struct dma_buf_sync s = {.flags = DMA_BUF_SYNC_RW};
				unsigned char *m = mmap(NULL, 12288, PROT_READ | PROT_WRITE,
							MAP_SHARED, fd, 0);
				REQUIRE(m != MAP_FAILED && !ioctl(fd, DMA_BUF_IOCTL_SYNC, &s));
				for (int i = 0; i < 12288; i++)
					REQUIRE(m[i] == (pass ? 0xab : 0));
				memset(m, 0xab, 12288);
				s.flags |= DMA_BUF_SYNC_END;
				REQUIRE(!ioctl(fd, DMA_BUF_IOCTL_SYNC, &s));
				REQUIRE(!munmap(m, 12288));
			}
			close(fd);
		}
	}
	close(ctl);
	long after = pool_kb();
	REQUIRE(after > before);
	puts("C1-OK ION: 2 heaps, 3 masks x 2 cache modes, zero/sync/remap, errors");
	req = (struct ion_allocation_data){ .len = 65536, .heap_id_mask = 1 };
	ctl = opened("/dev/ion", O_RDWR);
	REQUIRE(!ioctl(ctl, ION_IOC_ALLOC, &req));
	close(req.fd);
	long filled = pool_kb();
	REQUIRE(filled >= after + 64);
	REQUIRE(!ioctl(ctl, ION_IOC_ALLOC, &req));
	REQUIRE(pool_kb() == filled - 64);
	close(req.fd);
	REQUIRE(pool_kb() == filled);
	close(ctl);
	puts("C1-OK page pool: 64 KiB returned, reused and returned again");
}
#endif

static void dm(int ctl, unsigned long cmd)
{
	union {
		struct dm_ioctl io;
		unsigned char bytes[4096];
	} req = {0};
	struct dm_ioctl *io = &req.io;

	io->version[0] = 4;
	io->data_size = sizeof(req);
	io->data_start = sizeof(*io);
	strcpy(io->name, "c1-test");
	if (cmd == DM_TABLE_LOAD) {
		struct dm_target_spec *target = (void *)(req.bytes + io->data_start);
		char *params = (char *)(target + 1);

		io->target_count = 1;
		target->length = 32768; /* 16 MiB in sectors */
		strcpy(target->target_type, "linear");
		strcpy(params, "7:0 0");
		target->next = (sizeof(*target) + strlen(params) + 8) & ~7UL;
	}
	REQUIRE(ioctl(ctl, cmd, io) == 0);
}

#ifdef C1_MYT_FS
#include <sys/xattr.h>
static void check_data(const char *path, const char *expected)
{
	char data[5] = {0};
	int fd = opened(path, O_RDONLY);

	REQUIRE(read(fd, data, 4) == 4 && !strcmp(data, expected));
	close(fd);
}

static void test_layers(void)
{
	const char *dirs[] = {"lower", "upper", "work", "view", "normal", "temp"};
	const char opts[] = "lowerdir=/mnt/lower,upperdir=/mnt/upper,workdir=/mnt/work";
	const char normal[] = "lowerdir=/mnt/lower,upperdir=/mnt/normal,workdir=/mnt/temp";
	char path[80];
	int fd;

	for (unsigned int i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		snprintf(path, sizeof(path), "/mnt/%s", dirs[i]);
		REQUIRE(!mkdir(path, 0700));
	}
	fd = opened("/mnt/lower/base", O_CREAT | O_WRONLY | O_EXCL);
	REQUIRE(write(fd, "orig", 4) == 4);
	close(fd);
	REQUIRE(!mkdir("/mnt/lower/dir", 0700));
	REQUIRE(!mount("c1", "/mnt/view", "erofs", MS_NODEV | MS_NOSUID, opts));
	REQUIRE(!chmod("/mnt/view/base", 0640));
	REQUIRE(getxattr("/mnt/upper/base", "trusted.erofs.metacopy", NULL, 0) >= 0);
	REQUIRE(getxattr("/mnt/view/base", "trusted.erofs.metacopy", NULL, 0) == -1);
	REQUIRE(setxattr("/mnt/view/base", "trusted.erofs.redirect", "/x", 2, 0) == -1);
	check_data("/mnt/view/base", "orig");
	REQUIRE(!rename("/mnt/view/dir", "/mnt/view/moved"));
	REQUIRE(getxattr("/mnt/upper/moved", "trusted.erofs.redirect", NULL, 0) > 0);
	fd = opened("/mnt/view/base", O_WRONLY);
	REQUIRE(write(fd, "copy", 4) == 4 && !fsync(fd));
	close(fd);
	REQUIRE(!umount("/mnt/view"));
	check_data("/mnt/lower/base", "orig");
	check_data("/mnt/upper/base", "copy");
	REQUIRE(!mount("c1", "/mnt/view", "erofs", MS_NODEV | MS_NOSUID, opts));
	check_data("/mnt/view/base", "copy");
	REQUIRE(!access("/mnt/view/moved", F_OK) && access("/mnt/view/dir", F_OK));
	REQUIRE(!umount("/mnt/view"));
	REQUIRE(!mount("overlay", "/mnt/view", "overlay", 0, normal));
	REQUIRE(!chmod("/mnt/view/base", 0640));
	REQUIRE(getxattr("/mnt/normal/base", "trusted.overlay.metacopy", NULL, 0) >= 0);
	REQUIRE(getxattr("/mnt/normal/base", "trusted.erofs.metacopy", NULL, 0) < 0);
	REQUIRE(!umount("/mnt/view"));
	puts("C1-OK layered mounts: metacopy, redirect, copy-up, remount, separate overlay xattrs");
}
#endif

static void storage(void)
{
	int img = opened("/disk", O_RDWR), loop = opened("/dev/loop0", O_RDWR);
	int ctl = opened("/dev/mapper/control", O_RDWR);
	char value[4] = {0};
	int fd;

	REQUIRE(!ioctl(loop, LOOP_SET_FD, img));
	dm(ctl, DM_DEV_CREATE);
	dm(ctl, DM_TABLE_LOAD);
	dm(ctl, DM_DEV_SUSPEND); /* resume */
	REQUIRE(!mount("/dev/dm-0", "/mnt", "ext4", 0, NULL));
#ifdef C1_MYT_FS
	test_layers();
#endif
	fd = opened("/mnt/probe", O_WRONLY | O_CREAT | O_EXCL);
	REQUIRE(write(fd, "C1!", 3) == 3);
	REQUIRE(!fsync(fd));
	close(fd);
	REQUIRE(!umount("/mnt"));
	REQUIRE(!mount("/dev/dm-0", "/mnt", "ext4", MS_RDONLY, NULL));
	fd = opened("/mnt/probe", O_RDONLY);
	REQUIRE(read(fd, value, 3) == 3 && !strcmp(value, "C1!"));
	close(fd);
	REQUIRE(!umount("/mnt"));
	dm(ctl, DM_DEV_REMOVE);
	REQUIRE(!ioctl(loop, LOOP_CLR_FD, 0));
	close(ctl);
	close(loop);
	close(img);
	puts("C1-OK loop -> dm-linear -> ext4: rw/fsync/unmount/ro/read");
}

int main(void)
{
	const char *heaps[] = {"system", "system-uncached", "system-dma32",
			       "system-uncached-dma32", "cma", "cma-uncached"};
	char path[100], vers[16] = {0};

	if (getpid() != 1 || access("/c1-virt-only", F_OK))
		return 2;
	setbuf(stdout, NULL);
	REQUIRE(!mount("devtmpfs", "/dev", "devtmpfs", 0, NULL));
	REQUIRE(!mount("proc", "/proc", "proc", 0, NULL));
	REQUIRE(!mount("sysfs", "/sys", "sysfs", 0, NULL));
	REQUIRE(!mount("selinuxfs", "/sys/fs/selinux", "selinuxfs", 0, NULL));
	int fd = opened("/sys/fs/selinux/policyvers", O_RDONLY);
	REQUIRE(read(fd, vers, sizeof(vers)-1) > 0 && atoi(vers) >= 33);
	close(fd);
	printf("C1-OK global SELinux policyvers=%s (no namespace test)\n", vers);
	test_binder();
	test_buffer("/dev/ashmem", 0);
	for (size_t i = 0; i < sizeof(heaps)/sizeof(*heaps); i++) {
		snprintf(path, sizeof(path), "/dev/dma_heap/%s", heaps[i]);
		test_buffer(path, 1);
	}
#ifdef C1_ION
	ion_buffers();
#endif
	storage();
	puts("C1-VIRT-PASS");
	reboot(RB_POWER_OFF);
	return 0;
}
