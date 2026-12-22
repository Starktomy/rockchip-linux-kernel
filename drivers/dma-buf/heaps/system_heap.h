/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _C1_SYSTEM_HEAP_H
#define _C1_SYSTEM_HEAP_H
struct dma_buf *system_heap_alloc_contiguous(struct dma_heap *heap, size_t len);
#endif
