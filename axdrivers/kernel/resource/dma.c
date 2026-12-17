#include "axdrv_resource.h"
#include <axdrivers/dma.h>
#include "pmm.h"
#include "iommu.h"

struct axdrv_resource *axdrv_dma_alloc(struct axdrv_device *device,
                                       uint64_t pages)
{
    if (!device || pages == 0)
        return 0;
    /* Fail closed: the private AMD-Vi domain for this device must
       be created and verified (command completion) first. */
    if (!iommu_device_isolated(device) &&
        iommu_device_attach_isolated(device) != 0)
        return 0;
    if (!iommu_device_isolated(device))
        return 0;
    struct axdrv_resource *r = axdrv_resource_find_in_use(
        AXDRV_RESOURCE_DMA, 0, pages);
    if (r)
        return r;
    r = axdrv_resource_create(AXDRV_RESOURCE_DMA, AXDRV_BUS_PCI,
                              0, pages);
    if (!r)
        return 0;
    void *phys = pmm_alloc_frames(pages);
    if (!phys)
    {
        axdrv_resource_destroy(r);
        return 0;
    }
    r->handle = phys;
    r->state = AXDRV_RESOURCE_IN_USE;
    /* Device-held: release_all_resources() must destroy this
       record exactly once (it is also in the registry). */
    if (axdrv_device_add_resource(device, r) != 0)
    {
        if (r->handle)
            pmm_free_frames(phys, pages);
        r->handle = 0;
        r->state = AXDRV_RESOURCE_FREE;
        axdrv_resource_destroy(r);
        return 0;
    }
    return r;
}

void axdrv_dma_release(struct axdrv_resource *r)
{
    if (!r || r->state != AXDRV_RESOURCE_IN_USE)
        return;
    if (r->handle)
    {
        pmm_free_frames((void *)(uintptr_t)r->handle, r->size);
        r->handle = 0;
    }
    r->state = AXDRV_RESOURCE_FREE;
}
