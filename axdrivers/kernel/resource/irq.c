#include "axdrv_resource.h"
#include <axdrivers/irq.h>
#include "hal/cshim.h"

struct axdrv_resource *axdrv_irq_acquire(int irq,
                                          axdrv_irq_handler_t fn,
                                          void *ctx)
{
    struct axdrv_resource *r = axdrv_resource_find_in_use(
        AXDRV_RESOURCE_IRQ, (uint64_t)irq, 0);
    if (r)
        return r;
    r = axdrv_resource_create(AXDRV_RESOURCE_IRQ, AXDRV_BUS_NONE,
                              (uint64_t)irq, 0);
    if (!r)
        return 0;
    if (hal_irq_register(irq, (hal_irq_handler_t)fn, ctx) != 0)
    {
        axdrv_resource_destroy(r);
        return 0;
    }
    hal_irq_route(irq, (uint8_t)irq, 0);
    r->handle = ctx;
    r->state = AXDRV_RESOURCE_IN_USE;
    return r;
}

void axdrv_irq_release(struct axdrv_resource *r)
{
    if (!r || r->state != AXDRV_RESOURCE_IN_USE)
        return;
    hal_irq_unregister((int)r->offset);
    r->handle = 0;
    r->state = AXDRV_RESOURCE_FREE;
}
