#ifndef AXDRV_MMIO_H
#define AXDRV_MMIO_H

#include <stdint.h>
#include <axdrivers/resource.h>

/* Map `size` bytes at physical address `phys` (via the hal_mmio_map_phys
   shim). Returns the new resource record (registered in the global
   registry); release with axdrv_mmio_release(). Returns 0 on failure. */
struct axdrv_resource *axdrv_mmio_map(uint64_t phys, uint64_t size);

/* Release an MMIO resource: the record is destroyed (unregistered and
   freed). The x86 MMIO shim identity-maps in the bootstrap PDP and
   has no unmap, so no virtual range is unmapped. */
void axdrv_mmio_release(struct axdrv_resource *r);

#endif
