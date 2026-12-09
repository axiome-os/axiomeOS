#ifndef AXDRV_DMA_H
#define AXDRV_DMA_H

#include <stdint.h>
#include <axdrivers/resource.h>

/* Allocate `pages` physical frames, map them as DMA (vmm_mmap_phys)
   and return the new resource record (registered in the global
   registry). Returns 0 on failure. */
struct axdrv_resource *axdrv_dma_alloc(uint64_t pages);

/* Release a DMA resource: unmap the virtual range and free the
   frames. Destroys the record. */
void axdrv_dma_release(struct axdrv_resource *r);

#endif
