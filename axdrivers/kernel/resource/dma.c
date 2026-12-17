#include "axdrv_resource.h"
#include <axdrivers/dma.h>
#include "pmm.h"
#include "vmm.h"
#include "iommu.h"

struct axdrv_resource *axdrv_dma_alloc(struct axdrv_device *device,
                                       uint64_t pages)
{
    if (!device || !iommu_device_isolated(device) || pages == 0)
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
    void *v = vmm_mmap_phys((uint64_t)phys, (size_t)pages, MMU_WRITE);
    if (!v)
    {
        pmm_free_frames(phys, pages);
        axdrv_resource_destroy(r);
        return 0;
    }
    r->handle = v;
    r->state = AXDRV_RESOURCE_IN_USE;
    return r;
}

void axdrv_dma_release(struct axdrv_resource *r)
{
    if (!r || r->state != AXDRV_RESOURCE_IN_USE)
        return;
    void *v = (void *)r->handle;
    uint64_t n = r->size;
    for (uint64_t i = 0; i < n; i++)
        (void)vmm_unmap_page((uint64_t)((uint8_t *)v + i * PAGE_SIZE));
    uint64_t phys = vmm_virt_to_phys((uint64_t)(uintptr_t)v);
    pmm_free_frames((void *)(uintptr_t)phys, n);
    r->handle = 0;
    r->state = AXDRV_RESOURCE_FREE;
}
