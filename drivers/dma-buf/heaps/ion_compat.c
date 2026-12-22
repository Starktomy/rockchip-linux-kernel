// SPDX-License-Identifier: GPL-2.0
/* Android handle-free ION front end for the built-in system DMA heaps. */
#include <linux/compat.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/file.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/uaccess.h>
#include <uapi/linux/ion.h>

#include "system_heap.h"

static const struct ion_heap_data ion_heaps[] = {
	{ .name = "ion_system_contig_heap", .type = ION_HEAP_TYPE_SYSTEM_CONTIG,
	  .heap_id = 1 },
	{ .name = "ion_system_heap", .type = ION_HEAP_TYPE_SYSTEM, .heap_id = 0 },
};

static long ion_query(void __user *arg)
{
	struct ion_heap_query query;
	void __user *heaps;

	if (copy_from_user(&query, arg, sizeof(query)))
		return -EFAULT;
	if (query.reserved0 || query.reserved1 || query.reserved2)
		return -EINVAL;

	heaps = u64_to_user_ptr(query.heaps);
	if (heaps) {
		if (!query.cnt)
			return -EINVAL;
		query.cnt = min_t(u32, query.cnt, ARRAY_SIZE(ion_heaps));
		if (copy_to_user(heaps, ion_heaps, sizeof(ion_heaps[0]) * query.cnt))
			return -EFAULT;
	} else {
		query.cnt = ARRAY_SIZE(ion_heaps);
	}
	return copy_to_user(arg, &query, sizeof(query)) ? -EFAULT : 0;
}

static long ion_alloc(void __user *arg)
{
	struct ion_allocation_data req;
	struct dma_buf *buf = ERR_PTR(-ENODEV);
	struct dma_heap *heap;
	size_t len;
	int fd;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (!req.len || req.len > SIZE_MAX - (PAGE_SIZE - 1) ||
	    (req.flags & ~ION_FLAG_CACHED))
		return -EINVAL;
	len = PAGE_ALIGN(req.len);
	if ((len >> PAGE_SHIFT) > totalram_pages() / 2)
		return -ENOMEM;

	heap = dma_heap_find(req.flags & ION_FLAG_CACHED ? "system" : "system-uncached");
	if (!heap)
		return -ENODEV;
	/* Higher ID first. Never fall back to scattered pages for mask 2. */
	if (req.heap_id_mask & BIT(1))
		buf = system_heap_alloc_contiguous(heap, len);
	if (IS_ERR(buf) && (req.heap_id_mask & BIT(0)))
		buf = dma_heap_buffer_alloc(heap, len, O_RDWR | O_CLOEXEC, 0);
	if (IS_ERR(buf))
		return PTR_ERR(buf);

	/* Keep the fd private until the reply has been copied successfully. */
	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0) {
		dma_buf_put(buf);
		return fd;
	}
	req.fd = fd;
	req.unused = 0;
	if (copy_to_user(arg, &req, sizeof(req))) {
		put_unused_fd(fd);
		dma_buf_put(buf);
		return -EFAULT;
	}
	fd_install(fd, buf->file);
	return 0;
}

static long ion_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case ION_IOC_ALLOC:
		return ion_alloc((void __user *)arg);
	case ION_IOC_HEAP_QUERY:
		return ion_query((void __user *)arg);
	default:
		return -ENOTTY;
	}
}

static const struct file_operations ion_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = ion_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.llseek = no_llseek,
};

static struct miscdevice ion_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "ion",
	.fops = &ion_fops,
};

static int __init ion_compat_init(void)
{
	if (!dma_heap_find("system") || !dma_heap_find("system-uncached"))
		return -ENODEV;
	return misc_register(&ion_dev);
}
late_initcall(ion_compat_init);
MODULE_LICENSE("GPL");
