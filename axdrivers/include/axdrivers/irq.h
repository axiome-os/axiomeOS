#ifndef AXDRV_IRQ_H
#define AXDRV_IRQ_H

#include <stdint.h>
#include <stddef.h>
#include <axdrivers/resource.h>

/* Device interrupt handler, mirroring the C++ HAL signature. */
typedef void (*axdrv_irq_handler_t)(void *ctx, void *frame);

/* Acquire an interrupt line: routes the line to a vector, registers
   `fn`/`ctx` for it. Returns the new resource record (registered in
   the global registry); release with axdrv_irq_release(). Returns 0
   on failure. */
struct axdrv_resource *axdrv_irq_acquire(int irq,
                                          axdrv_irq_handler_t fn,
                                          void *ctx);

/* Release an IRQ resource: unregisters the handler and destroys the
   record. */
void axdrv_irq_release(struct axdrv_resource *r);

#endif
