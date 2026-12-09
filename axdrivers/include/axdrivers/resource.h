#ifndef AXDRV_RESOURCE_H
#define AXDRV_RESOURCE_H

#include <stdint.h>
#include <stddef.h>
#include <axdrivers/device.h>

/* Resource kinds. */
enum axdrv_resource_kind {
    AXDRV_RESOURCE_MMIO = 1,
    AXDRV_RESOURCE_IRQ,
    AXDRV_RESOURCE_DMA,
    AXDRV_RESOURCE_PCI_CONFIG,
    AXDRV_RESOURCE_PORT_IO
};

/* Resource lifecycle states. */
enum axdrv_resource_state {
    AXDRV_RESOURCE_FREE = 0,
    AXDRV_RESOURCE_IN_USE
};

/* A resource record: identity plus where the resource lives in the
   bus/irq space and how much of it there is.

   - MMIO: offset = physical address, size = byte size.
   - IRQ:   offset = irq line, size = 0.
   - DMA:   offset = 0, size = page count.
   - PCI config and port I/O are stateless (access goes through
     the PCI config accessors and the portio shims). */
struct axdrv_resource {
    uint64_t id;
    int kind;
    enum axdrv_bus bus;
    uint64_t offset;
    uint64_t size;
    enum axdrv_resource_state state;
    void *handle;      /* mapped virt addr (MMIO/DMA), irq ctx (IRQ) */
    struct axdrv_resource *next;
};

/* Registry. */
void axdrv_resource_register(struct axdrv_resource *r);
void axdrv_resource_unregister(struct axdrv_resource *r);
struct axdrv_resource *axdrv_resource_find_by_id(uint64_t id);
void axdrv_resource_destroy(struct axdrv_resource *r);

/* Find an in-use resource with the given kind/offset/size (used to
   make acquire idempotent: asking twice for the same BAR/IRQ/DMA
   returns the existing record). */
struct axdrv_resource *axdrv_resource_find_in_use(int kind,
                                                  uint64_t offset,
                                                  uint64_t size);

/* Create an (unregistered, free) resource record. kind is one of
   AXDRV_RESOURCE_*; bus is the bus the resource belongs to. */
struct axdrv_resource *axdrv_resource_create(int kind, enum axdrv_bus bus,
                                             uint64_t offset, uint64_t size);

/* Device-held resources (struct axdrv_device.resources[]). */
int axdrv_device_add_resource(struct axdrv_device *dev,
                              struct axdrv_resource *r);
void axdrv_device_remove_resource(struct axdrv_device *dev, size_t index);
void axdrv_device_release_all_resources(struct axdrv_device *dev);

#endif
