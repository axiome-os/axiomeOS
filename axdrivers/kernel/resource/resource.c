#include "axdrv_resource.h"
#include "slab.h"
#include <stddef.h>
#include <string.h>

/* Resource registry: records are allocated by the callers (usually
   through the bus acquire functions), registered here, and destroyed
   through axdrv_resource_destroy(). */

static struct axdrv_resource *g_axdrv_resources;
static uint64_t g_axdrv_resource_next_id = 1;

void axdrv_resource_register(struct axdrv_resource *r)
{
    r->next = g_axdrv_resources;
    g_axdrv_resources = r;
}

void axdrv_resource_unregister(struct axdrv_resource *r)
{
    if (r == g_axdrv_resources)
    {
        g_axdrv_resources = r->next;
        r->next = 0;
        return;
    }
    for (struct axdrv_resource *p = g_axdrv_resources; p && p->next; p = p->next)
    {
        if (p->next == r)
        {
            p->next = r->next;
            r->next = 0;
            break;
        }
    }
}

struct axdrv_resource *axdrv_resource_find_by_id(uint64_t id)
{
    for (struct axdrv_resource *r = g_axdrv_resources; r; r = r->next)
        if (r->id == id)
            return r;
    return 0;
}

struct axdrv_resource *axdrv_resource_find_in_use(int kind,
                                                  uint64_t offset,
                                                  uint64_t size)
{
    for (struct axdrv_resource *r = g_axdrv_resources; r; r = r->next)
    {
        if (r->state != AXDRV_RESOURCE_IN_USE)
            continue;
        if (r->kind == kind && r->offset == offset && r->size == size)
            return r;
    }
    return 0;
}

struct axdrv_resource *axdrv_resource_create(int kind, enum axdrv_bus bus,
                                             uint64_t offset, uint64_t size)
{
    struct axdrv_resource *r = (struct axdrv_resource *)kmalloc(sizeof(*r));
    if (!r)
        return 0;
    memset(r, 0, sizeof(*r));
    r->id = g_axdrv_resource_next_id++;
    r->kind = kind;
    r->bus = bus;
    r->offset = offset;
    r->size = size;
    r->state = AXDRV_RESOURCE_FREE;
    r->handle = 0;
    axdrv_resource_register(r);
    return r;
}

/* Release the bus resource behind `r` (unmap/unregister/free the
   underlying resource depending on the kind). The record itself is
   left alone; axdrv_resource_destroy() unregisters and frees it. */
void axdrv_resource_release(struct axdrv_resource *r)
{
    if (!r || r->state != AXDRV_RESOURCE_IN_USE)
        return;
    switch (r->kind)
    {
    case AXDRV_RESOURCE_MMIO:
        axdrv_mmio_release(r);
        break;
    case AXDRV_RESOURCE_IRQ:
        axdrv_irq_release(r);
        break;
    case AXDRV_RESOURCE_DMA:
        axdrv_dma_release(r);
        break;
    default:
        break;  /* PCI config and port I/O are stateless */
    }
    r->state = AXDRV_RESOURCE_FREE;
}

void axdrv_resource_destroy(struct axdrv_resource *r)
{
    if (!r)
        return;
    axdrv_resource_release(r);
    axdrv_resource_unregister(r);
    kfree(r);
}

/* Device-held resources: dev->resources is an array of pointers to
   axdrv_resource records. The records stay registered in the global
   registry until they are destroyed, so find_in_use() idempotency
   still sees them; release paths destroy the records once. */

int axdrv_device_add_resource(struct axdrv_device *dev,
                              struct axdrv_resource *r)
{
    if (!dev || !r)
        return -1;
    size_t n = dev->resource_count;
    struct axdrv_resource **np = (struct axdrv_resource **)kmalloc(
        (n + 1) * sizeof(*np));
    if (!np)
        return -1;
    for (size_t i = 0; i < n; i++)
        np[i] = dev->resources[i];
    np[n] = r;
    if (n > 0)
        kfree(dev->resources);
    dev->resources = np;
    dev->resource_count = n + 1;
    return 0;
}

void axdrv_device_remove_resource(struct axdrv_device *dev, size_t index)
{
    if (!dev || index >= dev->resource_count)
        return;
    struct axdrv_resource *r = dev->resources[index];
    dev->resources[index] = dev->resources[dev->resource_count - 1];
    dev->resource_count--;
    if (dev->resource_count == 0)
    {
        kfree(dev->resources);
        dev->resources = 0;
    }
    /* The record is dropped from the device; destroy it so it is
       unregistered and freed exactly once (the registry still
       holds it). */
    axdrv_resource_destroy(r);
}

void axdrv_device_release_all_resources(struct axdrv_device *dev)
{
    if (!dev)
        return;
    for (size_t i = 0; i < dev->resource_count; i++)
        axdrv_resource_destroy(dev->resources[i]);
    if (dev->resource_count > 0)
    {
        kfree(dev->resources);
        dev->resources = 0;
    }
    dev->resource_count = 0;
}
