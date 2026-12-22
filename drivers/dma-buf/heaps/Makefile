# SPDX-License-Identifier: GPL-2.0
obj-$(CONFIG_DMABUF_HEAPS_PAGE_POOL)	+= page_pool.o
ifeq ($(CONFIG_DMABUF_HEAPS_C1)$(CONFIG_DMABUF_HEAPS_PAGE_POOL),yy)
obj-$(CONFIG_DMABUF_HEAPS_SYSTEM)	+= rk_system_heap.o
obj-$(CONFIG_DMABUF_HEAPS_CMA)		+= rk_cma_heap.o
else
obj-$(CONFIG_DMABUF_HEAPS_SYSTEM)	+= system_heap.o
obj-$(CONFIG_DMABUF_HEAPS_CMA)		+= cma_heap.o
endif
obj-$(CONFIG_DMABUF_HEAPS_SRAM)		+= sram_heap.o
obj-$(CONFIG_ION_SYSTEM_HEAP)		+= ion_compat.o
