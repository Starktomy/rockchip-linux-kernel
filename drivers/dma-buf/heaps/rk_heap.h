/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ROCKCHIP_DMA_HEAP_H
#define _ROCKCHIP_DMA_HEAP_H

#include <linux/dma-mapping.h>
#include <linux/slab.h>

/* A WC exporter uses its own device for the initial cache maintenance. */
static inline int set_heap_dev_dma(struct device *dev, u64 mask)
{
	int ret;

	ret = dma_coerce_mask_and_coherent(dev, mask);
	if (ret)
		return ret;
	if (!dev->dma_parms) {
		dev->dma_parms = devm_kzalloc(dev, sizeof(*dev->dma_parms), GFP_KERNEL);
		if (!dev->dma_parms)
			return -ENOMEM;
	}
	return dma_set_max_seg_size(dev, UINT_MAX);
}

#endif
