#include "axdrv_resource.h"
#include <axdrivers/mmio.h>
#include "hal/cshim.h"

struct axdrv_resource *axdrv_mmio_map(uint64_t phys, uint64_t size)
{
    /* Idempotent acquire: an identical MMIO resource that is already
       in use is reused instead of mapped twice. */
    struct axdrv_resource *r = axdrv_resource_find_in_use(
        AXDRV_RESOURCE_MMIO, phys, size);
    if (r)
        return r;
    r = axdrv_resource_create(AXDRV_RESOURCE_MMIO, AXDRV_BUS_PCI,
                              phys, size);
    if (!r)
        return 0;
    void *v = hal_mmio_map_phys(phys, (size_t)size);
    if (!v)
    {
        axdrv_resource_destroy(r);
        return 0;
    }
    r->handle = v;
    r->state = AXDRV_RESOURCE_IN_USE;
    return r;
}

void axdrv_mmio_release(struct axdrv_resource *r)
{
    if (!r || r->state != AXDRV_RESOURCE_IN_USE)
        return;
    /* The x86 MMIO shim identity-maps in the bootstrap PDP and has
       no unmap; just drop the handle. */
    r->handle = 0;
    r->state = AXDRV_RESOURCE_FREE;
}
