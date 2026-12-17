#ifndef AXDRV_DMA_H
#define AXDRV_DMA_H

#include <stdint.h>
#include <axdrivers/resource.h>

/* Allocate DMA backing only for a device attached to a verified isolated
   IOMMU domain. Until the kernel IOMMU backend can prove that isolation, this
   function fails closed and returns 0. The frames are kernel-allocated;
   the broker maps them into an explicit user VA (MMU_SHARED) for the
   session. */
struct axdrv_resource *axdrv_dma_alloc(struct axdrv_device *device,
                                       uint64_t pages);

/* Release a DMA resource: free the frames. The record itself is
   destroyed by its owning device (or registry destroy). */
void axdrv_dma_release(struct axdrv_resource *r);

#endif
