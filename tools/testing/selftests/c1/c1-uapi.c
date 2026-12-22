// SPDX-License-Identifier: GPL-2.0
/* Device ABI checks for a running C1 board and the diskless virt guest. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/android/binder.h>
#include <linux/dma-buf.h>
#ifdef C1_RK_PHYS
#include "dma-heap.h"
#else
#include <linux/dma-heap.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ashmem.h"

#define REQUIRE(expr) do { \
	if (!(expr)) { \
		printf("C1-FAIL line %d: %s\n", __LINE__, #expr); \
		exit(1); \
	} \
} while (0)

static int opened(const char *path, int flags)
{
	int fd = open(path, flags | O_CLOEXEC);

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

/* Exercise high-order blocks and a tail of 11 bank-interleaved pages. */
static void test_multipage(const char *name)
{
	const unsigned int pages = 256 + 16 + 11, size = pages * 4096;
	const unsigned int offsets[] = {0, 255, 272};
	struct dma_heap_allocation_data req = { .fd_flags = O_RDWR | O_CLOEXEC };
	char path[80];

	snprintf(path, sizeof(path), "/dev/dma_heap/%s", name);
	int ctl = opened(path, O_RDONLY);

	REQUIRE(ioctl(ctl, DMA_HEAP_IOCTL_ALLOC, &req) == -1 && errno == EINVAL);
	req.len = size - 17;
	REQUIRE(!ioctl(ctl, DMA_HEAP_IOCTL_ALLOC, &req));
	int fd = req.fd;

	REQUIRE(lseek(fd, 0, SEEK_END) == size);
	REQUIRE(fcntl(fd, F_GETFD) == FD_CLOEXEC);
	REQUIRE(mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, size) == MAP_FAILED &&
		errno == EINVAL);
	for (unsigned int pass = 0; pass < 3; pass++) {
		struct dma_buf_sync sync = { .flags = DMA_BUF_SYNC_RW };
		unsigned int offset = offsets[pass] * 4096;
		unsigned int *p = mmap(NULL, size - offset, PROT_READ | PROT_WRITE,
				       MAP_SHARED, fd, offset);

		REQUIRE(p != MAP_FAILED && !ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync));
		if (!pass) {
			for (unsigned int i = 0; i < size / sizeof(*p); i++)
				REQUIRE(!p[i]);
		}
		for (unsigned int i = offsets[pass]; i < pages; i++) {
			unsigned int *tag = p + (i - offsets[pass]) * 4096 / sizeof(*p);

			if (!pass)
				*tag = i + 1234;
			else
				REQUIRE(*tag == i + 1234);
		}
		sync.flags |= DMA_BUF_SYNC_END;
		REQUIRE(!ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync));
		REQUIRE(!munmap(p, size - offset));
	}
#ifdef C1_RK_PHYS
	/* Query only our own FD. Never log an address. */
	int cma = opened("/dev/dma_heap/cma", O_RDONLY);
	struct dma_heap_phys_data data = { .fd = fd };

	if (!strcmp(name, "cma")) {
		REQUIRE(!ioctl(cma, DMA_HEAP_IOCTL_GET_PHYS, &data));
		REQUIRE(!(data.paddr & 4095));
	} else {
		REQUIRE(ioctl(cma, DMA_HEAP_IOCTL_GET_PHYS, &data) == -1 && errno == EINVAL);
	}
	close(cma);
#endif
	close(fd);
	close(ctl);
	printf("C1-OK multipage %s: 283 pages, offsets 255/272, bounds\n", name);
}

static void ion_buffers(int isolated)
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
	if (isolated) {
		req.heap_id_mask = 1;
		req.len = ~0ULL;
		REQUIRE(ioctl(ctl, ION_IOC_ALLOC, &req) == -1 && errno == EINVAL);
	}
	long before = pool_kb();

	for (int mask = 1; mask <= 3; mask++) {
		for (int flags = 0; flags < 2; flags++) {
			int initially_zero = 1;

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
				for (int i = 0; i < 12288; i++) {
					if (pass)
						REQUIRE(m[i] == 0xab);
					else if (m[i])
						initially_zero = 0;
				}
				if (!pass) {
					/* Identify the case before readback. */
					printf("C1-OBS ION mask=%d cached=%d initially_zero=%d\n",
					       mask, flags, initially_zero);
					if (isolated)
						REQUIRE(initially_zero);
					memset(m, 0xab, 12288);
				}
				s.flags |= DMA_BUF_SYNC_END;
				REQUIRE(!ioctl(fd, DMA_BUF_IOCTL_SYNC, &s));
				REQUIRE(!munmap(m, 12288));
			}
			close(fd);
		}
	}
	close(ctl);
	puts("C1-OK ION: 2 heaps, 3 masks x 2 cache modes, sync/remap, errors");
	/* Other clients can change these global counters on a running board. */
	if (!isolated)
		return;
	long after = pool_kb();

	REQUIRE(after > before);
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

#ifdef C1_INPUT
void test_input(int isolated);
#endif

int main(void)
{
	static const char * const heaps[] = {"system", "system-uncached", "system-dma32",
			       "system-uncached-dma32", "cma", "cma-uncached"};
	char path[100];

	setbuf(stdout, NULL);
	REQUIRE(sysconf(_SC_PAGESIZE) == 4096);
	test_binder();
	test_buffer("/dev/ashmem", 0);
	for (size_t i = 0; i < sizeof(heaps)/sizeof(*heaps); i++) {
		snprintf(path, sizeof(path), "/dev/dma_heap/%s", heaps[i]);
		test_buffer(path, 1);
	}
#ifdef C1_ION
	ion_buffers(getppid() == 1 && !access("/c1-virt-only", F_OK));
	for (size_t i = 0; i < sizeof(heaps) / sizeof(*heaps); i++)
		test_multipage(heaps[i]);
#ifdef C1_RK_PHYS
	puts("C1-OK CMA: own FD accepted, other heaps rejected");
#endif
#endif
#ifdef C1_INPUT
	test_input(getppid() == 1 && !access("/c1-virt-only", F_OK));
#endif
	puts("C1-UAPI-PASS");
	return 0;
}
