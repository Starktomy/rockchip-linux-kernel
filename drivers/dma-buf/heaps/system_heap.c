// SPDX-License-Identifier: GPL-2.0
/*
 * DMABUF System heap exporter
 *
 * Copyright (C) 2011 Google, Inc.
 * Copyright (C) 2019, 2020 Linaro Ltd.
 *
 * Portions based off of Andrew Davis' SRAM heap:
 * Copyright (C) 2019 Texas Instruments Incorporated - http://www.ti.com/
 *	Andrew F. Davis <afd@ti.com>
 */

#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/dma-heap.h>
#include <linux/err.h>
#include <linux/highmem.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>

#include "page_pool.h"
#include "system_heap.h"

struct system_heap_type {
	const char *name;
	bool uncached;
	bool dma32;
	bool ready;
};

static struct system_heap_type system_heaps[] = {
	{ .name = "system" },
	{ .name = "system-uncached", .uncached = true },
#ifdef CONFIG_DMABUF_HEAPS_C1
	{ .name = "system-dma32", .dma32 = true },
	{ .name = "system-uncached-dma32", .uncached = true, .dma32 = true },
#endif
};

struct system_heap_buffer {
	struct dma_heap *heap;
	struct list_head attachments;
	struct mutex lock;
	unsigned long len;
	struct sg_table sg_table;
	int vmap_cnt;
	void *vaddr;

	bool uncached;
};

struct dma_heap_attachment {
	struct device *dev;
	struct sg_table *table;
	struct list_head list;
	bool mapped;

	bool uncached;
};

#define LOW_ORDER_GFP (GFP_HIGHUSER | __GFP_ZERO)
#define HIGH_ORDER_GFP  (((GFP_HIGHUSER | __GFP_ZERO | __GFP_NOWARN \
				| __GFP_NORETRY) & ~__GFP_RECLAIM) \
				| __GFP_COMP)
static gfp_t order_flags[] = {HIGH_ORDER_GFP, HIGH_ORDER_GFP, LOW_ORDER_GFP};
/*
 * The selection of the orders used for allocation (1MB, 64K, 4K) is designed
 * to match with the sizes often found in IOMMUs. Using order 4 pages instead
 * of order 0 pages can significantly improve the performance of many IOMMUs
 * by reducing TLB pressure and time spent updating page tables.
 */
static const unsigned int orders[] = {8, 4, 0};
#define NUM_ORDERS ARRAY_SIZE(orders)

/* Cached and WC buffers share a pool, but never cross the DMA32 boundary. */
static struct dmabuf_page_pool *pools[2][NUM_ORDERS];

static gfp_t system_heap_gfp(unsigned int i, bool dma32)
{
	gfp_t flags = order_flags[i];

	if (dma32)
		flags = (flags & ~__GFP_HIGHMEM) | GFP_DMA32;
	return flags;
}

static void system_heap_recycle(struct dma_heap *heap, struct page *page)
{
	struct system_heap_type *type = dma_heap_get_drvdata(heap);
	unsigned int order = compound_order(page);
	unsigned int i, j;

	if (IS_ENABLED(CONFIG_DMABUF_HEAPS_PAGE_POOL)) {
		for (i = 0; i < NUM_ORDERS; i++) {
			struct dmabuf_page_pool *pool = pools[type->dma32][i];

			if (orders[i] != order || !pool)
				continue;
			for (j = 0; j < (1U << order); j++)
				clear_highpage(nth_page(page, j));
			dmabuf_page_pool_free(pool, page);
			return;
		}
	}
	__free_pages(page, order);
}

static struct sg_table *dup_sg_table(struct sg_table *table)
{
	struct sg_table *new_table;
	int ret, i;
	struct scatterlist *sg, *new_sg;

	new_table = kzalloc(sizeof(*new_table), GFP_KERNEL);
	if (!new_table)
		return ERR_PTR(-ENOMEM);

	ret = sg_alloc_table(new_table, table->orig_nents, GFP_KERNEL);
	if (ret) {
		kfree(new_table);
		return ERR_PTR(-ENOMEM);
	}

	new_sg = new_table->sgl;
	for_each_sgtable_sg(table, sg, i) {
		sg_set_page(new_sg, sg_page(sg), sg->length, sg->offset);
		new_sg = sg_next(new_sg);
	}

	return new_table;
}

static int system_heap_attach(struct dma_buf *dmabuf,
			      struct dma_buf_attachment *attachment)
{
	struct system_heap_buffer *buffer = dmabuf->priv;
	struct dma_heap_attachment *a;
	struct sg_table *table;

	a = kzalloc(sizeof(*a), GFP_KERNEL);
	if (!a)
		return -ENOMEM;

	table = dup_sg_table(&buffer->sg_table);
	if (IS_ERR(table)) {
		kfree(a);
		return -ENOMEM;
	}

	a->table = table;
	a->dev = attachment->dev;
	INIT_LIST_HEAD(&a->list);
	a->mapped = false;
	a->uncached = buffer->uncached;
	attachment->priv = a;

	mutex_lock(&buffer->lock);
	list_add(&a->list, &buffer->attachments);
	mutex_unlock(&buffer->lock);

	return 0;
}

static void system_heap_detach(struct dma_buf *dmabuf,
			       struct dma_buf_attachment *attachment)
{
	struct system_heap_buffer *buffer = dmabuf->priv;
	struct dma_heap_attachment *a = attachment->priv;

	mutex_lock(&buffer->lock);
	list_del(&a->list);
	mutex_unlock(&buffer->lock);

	sg_free_table(a->table);
	kfree(a->table);
	kfree(a);
}

static struct sg_table *system_heap_map_dma_buf(struct dma_buf_attachment *attachment,
						enum dma_data_direction direction)
{
	struct dma_heap_attachment *a = attachment->priv;
	struct sg_table *table = a->table;
	int attr = attachment->dma_map_attrs;
	int ret;

	if (a->uncached)
		attr |= DMA_ATTR_SKIP_CPU_SYNC;

	ret = dma_map_sgtable(attachment->dev, table, direction, attr);
	if (ret)
		return ERR_PTR(ret);

	a->mapped = true;
	return table;
}

static void system_heap_unmap_dma_buf(struct dma_buf_attachment *attachment,
				      struct sg_table *table,
				      enum dma_data_direction direction)
{
	struct dma_heap_attachment *a = attachment->priv;
	int attr = attachment->dma_map_attrs;

	if (a->uncached)
		attr |= DMA_ATTR_SKIP_CPU_SYNC;
	a->mapped = false;
	dma_unmap_sgtable(attachment->dev, table, direction, attr);
}

static int system_heap_dma_buf_begin_cpu_access(struct dma_buf *dmabuf,
						enum dma_data_direction direction)
{
	struct system_heap_buffer *buffer = dmabuf->priv;
	struct dma_heap_attachment *a;

	mutex_lock(&buffer->lock);

	if (buffer->vmap_cnt)
		invalidate_kernel_vmap_range(buffer->vaddr, buffer->len);

	if (!buffer->uncached) {
		list_for_each_entry(a, &buffer->attachments, list) {
			if (!a->mapped)
				continue;
			dma_sync_sgtable_for_cpu(a->dev, a->table, direction);
		}
	}
	mutex_unlock(&buffer->lock);

	return 0;
}

static int system_heap_dma_buf_end_cpu_access(struct dma_buf *dmabuf,
					      enum dma_data_direction direction)
{
	struct system_heap_buffer *buffer = dmabuf->priv;
	struct dma_heap_attachment *a;

	mutex_lock(&buffer->lock);

	if (buffer->vmap_cnt)
		flush_kernel_vmap_range(buffer->vaddr, buffer->len);

	if (!buffer->uncached) {
		list_for_each_entry(a, &buffer->attachments, list) {
			if (!a->mapped)
				continue;
			dma_sync_sgtable_for_device(a->dev, a->table, direction);
		}
	}
	mutex_unlock(&buffer->lock);

	return 0;
}

static int system_heap_sgl_sync_range(struct device *dev,
				      struct sg_table *sgt,
				      unsigned int offset,
				      unsigned int length,
				      enum dma_data_direction dir,
				      bool for_cpu)
{
	struct scatterlist *sg;
	unsigned int len = 0;
	dma_addr_t sg_dma_addr;
	int i;

	for_each_sgtable_sg(sgt, sg, i) {
		unsigned int sg_offset, sg_left, size = 0;

		sg_dma_addr = sg_phys(sg);

		len += sg->length;
		if (len <= offset)
			continue;

		sg_left = len - offset;
		sg_offset = sg->length - sg_left;

		size = (length < sg_left) ? length : sg_left;
		if (for_cpu)
			dma_sync_single_range_for_cpu(dev, sg_dma_addr,
						      sg_offset, size, dir);
		else
			dma_sync_single_range_for_device(dev, sg_dma_addr,
							 sg_offset, size, dir);

		offset += size;
		length -= size;

		if (length == 0)
			break;
	}

	return 0;
}

static int __maybe_unused
system_heap_dma_buf_begin_cpu_access_partial(struct dma_buf *dmabuf,
					     enum dma_data_direction direction,
					     unsigned int offset,
					     unsigned int len)
{
	struct system_heap_buffer *buffer = dmabuf->priv;
	struct dma_heap *heap = buffer->heap;
	struct sg_table *table = &buffer->sg_table;
	int ret;

	if (direction == DMA_TO_DEVICE)
		return 0;

	mutex_lock(&buffer->lock);
	if (buffer->vmap_cnt)
		invalidate_kernel_vmap_range(buffer->vaddr, buffer->len);

	if (buffer->uncached) {
		mutex_unlock(&buffer->lock);
		return 0;
	}

	ret = system_heap_sgl_sync_range(dma_heap_get_dev(heap), table,
					 offset, len, direction, true);
	mutex_unlock(&buffer->lock);

	return ret;
}

static int __maybe_unused
system_heap_dma_buf_end_cpu_access_partial(struct dma_buf *dmabuf,
					   enum dma_data_direction direction,
					   unsigned int offset,
					   unsigned int len)
{
	struct system_heap_buffer *buffer = dmabuf->priv;
	struct dma_heap *heap = buffer->heap;
	struct sg_table *table = &buffer->sg_table;
	int ret;

	mutex_lock(&buffer->lock);
	if (buffer->vmap_cnt)
		flush_kernel_vmap_range(buffer->vaddr, buffer->len);

	if (buffer->uncached) {
		mutex_unlock(&buffer->lock);
		return 0;
	}

	ret = system_heap_sgl_sync_range(dma_heap_get_dev(heap), table,
					 offset, len, direction, false);
	mutex_unlock(&buffer->lock);

	return ret;
}

static int system_heap_mmap(struct dma_buf *dmabuf, struct vm_area_struct *vma)
{
	struct system_heap_buffer *buffer = dmabuf->priv;
	struct sg_table *table = &buffer->sg_table;
	unsigned long addr = vma->vm_start;
	struct sg_page_iter piter;
	int ret;

	if (buffer->uncached)
		vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);

	for_each_sgtable_page(table, &piter, vma->vm_pgoff) {
		struct page *page = sg_page_iter_page(&piter);

		ret = remap_pfn_range(vma, addr, page_to_pfn(page), PAGE_SIZE,
				      vma->vm_page_prot);
		if (ret)
			return ret;
		addr += PAGE_SIZE;
		if (addr >= vma->vm_end)
			return 0;
	}
	return 0;
}

static void *system_heap_do_vmap(struct system_heap_buffer *buffer)
{
	struct sg_table *table = &buffer->sg_table;
	int npages = PAGE_ALIGN(buffer->len) / PAGE_SIZE;
	struct page **pages = vmalloc(sizeof(struct page *) * npages);
	struct page **tmp = pages;
	struct sg_page_iter piter;
	pgprot_t pgprot = PAGE_KERNEL;
	void *vaddr;

	if (!pages)
		return ERR_PTR(-ENOMEM);

	if (buffer->uncached)
		pgprot = pgprot_writecombine(PAGE_KERNEL);

	for_each_sgtable_page(table, &piter, 0) {
		WARN_ON(tmp - pages >= npages);
		*tmp++ = sg_page_iter_page(&piter);
	}

	vaddr = vmap(pages, npages, VM_MAP, pgprot);
	vfree(pages);

	if (!vaddr)
		return ERR_PTR(-ENOMEM);

	return vaddr;
}

static int system_heap_vmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	struct system_heap_buffer *buffer = dmabuf->priv;
	void *vaddr;
	int ret = 0;

	mutex_lock(&buffer->lock);
	if (buffer->vmap_cnt) {
		buffer->vmap_cnt++;
		iosys_map_set_vaddr(map, buffer->vaddr);
		goto out;
	}

	vaddr = system_heap_do_vmap(buffer);
	if (IS_ERR(vaddr)) {
		ret = PTR_ERR(vaddr);
		goto out;
	}

	buffer->vaddr = vaddr;
	buffer->vmap_cnt++;
	iosys_map_set_vaddr(map, buffer->vaddr);
out:
	mutex_unlock(&buffer->lock);

	return ret;
}

static void system_heap_vunmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	struct system_heap_buffer *buffer = dmabuf->priv;

	mutex_lock(&buffer->lock);
	if (!--buffer->vmap_cnt) {
		vunmap(buffer->vaddr);
		buffer->vaddr = NULL;
	}
	mutex_unlock(&buffer->lock);
	iosys_map_clear(map);
}

static void system_heap_dma_buf_release(struct dma_buf *dmabuf)
{
	struct system_heap_buffer *buffer = dmabuf->priv;
	struct sg_table *table;
	struct scatterlist *sg;
	int i;

	table = &buffer->sg_table;
	for_each_sgtable_sg(table, sg, i) {
		struct page *page = sg_page(sg);

		system_heap_recycle(buffer->heap, page);
	}
	sg_free_table(table);
	kfree(buffer);
}

static const struct dma_buf_ops system_heap_buf_ops = {
	.attach = system_heap_attach,
	.detach = system_heap_detach,
	.map_dma_buf = system_heap_map_dma_buf,
	.unmap_dma_buf = system_heap_unmap_dma_buf,
	.begin_cpu_access = system_heap_dma_buf_begin_cpu_access,
	.end_cpu_access = system_heap_dma_buf_end_cpu_access,
#ifdef CONFIG_DMABUF_PARTIAL
	.begin_cpu_access_partial = system_heap_dma_buf_begin_cpu_access_partial,
	.end_cpu_access_partial = system_heap_dma_buf_end_cpu_access_partial,
#endif
	.mmap = system_heap_mmap,
	.vmap = system_heap_vmap,
	.vunmap = system_heap_vunmap,
	.release = system_heap_dma_buf_release,
};

static struct page *alloc_largest_available(unsigned long size,
					    unsigned int max_order, bool dma32)
{
	struct page *page;
	int i;

	for (i = 0; i < NUM_ORDERS; i++) {
		if (size <  (PAGE_SIZE << orders[i]))
			continue;
		if (max_order < orders[i])
			continue;

		if (IS_ENABLED(CONFIG_DMABUF_HEAPS_PAGE_POOL) && pools[dma32][i])
			page = dmabuf_page_pool_alloc(pools[dma32][i]);
		else
			page = alloc_pages(system_heap_gfp(i, dma32), orders[i]);
		if (!page)
			continue;
		if (dma32 && page_to_phys(page) + page_size(page) - 1 > DMA_BIT_MASK(32)) {
			__free_pages(page, orders[i]);
			continue;
		}
		return page;
	}
	return NULL;
}

static struct dma_buf *system_heap_allocate(struct dma_heap *heap,
					       unsigned long len,
					       unsigned long fd_flags,
					       bool contiguous)
{
	struct system_heap_type *type = dma_heap_get_drvdata(heap);
	struct system_heap_buffer *buffer;
	DEFINE_DMA_BUF_EXPORT_INFO(exp_info);
	unsigned long size_remaining = len;
	unsigned int max_order = orders[0];
	struct dma_buf *dmabuf;
	struct sg_table *table;
	struct scatterlist *sg;
	struct list_head pages;
	struct page *page, *tmp_page;
	int i, ret = -ENOMEM;

	if (!smp_load_acquire(&type->ready))
		return ERR_PTR(-EBUSY);

	buffer = kzalloc(sizeof(*buffer), GFP_KERNEL);
	if (!buffer)
		return ERR_PTR(-ENOMEM);

	INIT_LIST_HEAD(&buffer->attachments);
	mutex_init(&buffer->lock);
	buffer->heap = heap;
	buffer->len = len;
	buffer->uncached = type->uncached;

	INIT_LIST_HEAD(&pages);
	i = 0;
	while (size_remaining > 0) {
		/*
		 * Avoid trying to allocate memory if the process
		 * has been killed by SIGKILL
		 */
		if (fatal_signal_pending(current)) {
			ret = -EINTR;
			goto free_buffer;
		}

		if (contiguous) {
			unsigned int order = get_order(len);

			if (order >= MAX_ORDER)
				goto free_buffer;
			page = alloc_pages(GFP_HIGHUSER | __GFP_ZERO | __GFP_COMP |
					   __GFP_NOWARN | __GFP_NORETRY, order);
		} else {
			page = alloc_largest_available(size_remaining, max_order,
						       type->dma32);
		}
		if (!page)
			goto free_buffer;

		list_add_tail(&page->lru, &pages);
		size_remaining -= min(size_remaining, page_size(page));
		max_order = compound_order(page);
		i++;
	}

	table = &buffer->sg_table;
	if (sg_alloc_table(table, i, GFP_KERNEL))
		goto free_buffer;

	sg = table->sgl;
	list_for_each_entry_safe(page, tmp_page, &pages, lru) {
		sg_set_page(sg, page, min(len, page_size(page)), 0);
		sg = sg_next(sg);
		list_del(&page->lru);
	}

	/* create the dmabuf */
	exp_info.exp_name = dma_heap_get_name(heap);
	exp_info.ops = &system_heap_buf_ops;
	exp_info.size = buffer->len;
	exp_info.flags = fd_flags;
	exp_info.priv = buffer;
	dmabuf = dma_buf_export(&exp_info);
	if (IS_ERR(dmabuf)) {
		ret = PTR_ERR(dmabuf);
		goto free_pages;
	}

	/*
	 * For uncached buffers, we need to initially flush cpu cache, since
	 * the __GFP_ZERO on the allocation means the zeroing was done by the
	 * cpu and thus it is likely cached. Map (and implicitly flush) and
	 * unmap it now so we don't get corruption later on.
	 */
	if (buffer->uncached) {
		ret = dma_map_sgtable(dma_heap_get_dev(heap), table, DMA_BIDIRECTIONAL, 0);
		if (ret) {
			dma_buf_put(dmabuf);
			return ERR_PTR(ret);
		}
		dma_unmap_sgtable(dma_heap_get_dev(heap), table, DMA_BIDIRECTIONAL, 0);
	}

	return dmabuf;

free_pages:
	for_each_sgtable_sg(table, sg, i) {
		struct page *p = sg_page(sg);

		__free_pages(p, compound_order(p));
	}
	sg_free_table(table);
free_buffer:
	list_for_each_entry_safe(page, tmp_page, &pages, lru)
		__free_pages(page, compound_order(page));
	kfree(buffer);

	return ERR_PTR(ret);
}

static struct dma_buf *system_heap_do_allocate(struct dma_heap *heap,
					       unsigned long len,
					       unsigned long fd_flags,
					       unsigned long heap_flags)
{
	return system_heap_allocate(heap, len, fd_flags, false);
}

#ifdef CONFIG_ION_SYSTEM_HEAP
/* Only called for the normal system and system-uncached heaps. */
struct dma_buf *system_heap_alloc_contiguous(struct dma_heap *heap, size_t len)
{
	return system_heap_allocate(heap, len, O_RDWR | O_CLOEXEC, true);
}
#endif

#ifdef CONFIG_DMABUF_HEAPS_PAGE_POOL
static long system_get_pool_size(struct dma_heap *heap)
{
	struct system_heap_type *type = dma_heap_get_drvdata(heap);
	unsigned long bytes = 0;
	int i;

	/* The cached heap already accounts for the shared WC pool. */
	if (type->uncached)
		return 0;
	for (i = 0; i < NUM_ORDERS; i++) {
		if (pools[type->dma32][i])
			bytes += dmabuf_page_pool_get_size(pools[type->dma32][i]);
	}
	return bytes;
}
#endif

static const struct dma_heap_ops system_heap_ops = {
	.allocate = system_heap_do_allocate,
#ifdef CONFIG_DMABUF_HEAPS_PAGE_POOL
	.get_pool_size = system_get_pool_size,
#endif
};

static int system_heap_create(void)
{
	unsigned int i;

	if (IS_ENABLED(CONFIG_DMABUF_HEAPS_PAGE_POOL)) {
		unsigned int zone;

		for (zone = 0; zone <= IS_ENABLED(CONFIG_DMABUF_HEAPS_C1); zone++)
			for (i = 0; i < NUM_ORDERS; i++)
				pools[zone][i] = dmabuf_page_pool_create(
					system_heap_gfp(i, zone), orders[i]);
	}
	for (i = 0; i < ARRAY_SIZE(system_heaps); i++) {
		struct system_heap_type *type = &system_heaps[i];
		struct dma_heap_export_info info = {
			.name = type->name, .ops = &system_heap_ops, .priv = type,
		};
		struct dma_heap *heap = dma_heap_add(&info);
		int ret;

		if (IS_ERR(heap))
			return PTR_ERR(heap);
		if (type->uncached) {
			u64 mask = type->dma32 ? DMA_BIT_MASK(32) : DMA_BIT_MASK(64);

			ret = dma_coerce_mask_and_coherent(dma_heap_get_dev(heap), mask);
			if (ret)
				return ret;
		}
		/* The cdev is visible before dma_heap_add() returns. */
		smp_store_release(&type->ready, true);
	}
	return 0;
}
module_init(system_heap_create);
MODULE_LICENSE("GPL v2");
