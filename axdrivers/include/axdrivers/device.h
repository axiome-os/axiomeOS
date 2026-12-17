#ifndef AXDRV_DEVICE_H
#define AXDRV_DEVICE_H

#include <stdint.h>
#include <stddef.h>
#include "driver.h"

enum axdrv_bus {
    AXDRV_BUS_NONE = 0,
    AXDRV_BUS_PCI,
    AXDRV_BUS_USB,
    AXDRV_BUS_VIRTIO,
    AXDRV_BUS_ACPI
};

/* Defined in resource.h (Phase 3). */
struct axdrv_resource;

struct axdrv_device {
    uint64_t id;
    enum axdrv_bus bus;
    enum axdrv_state state;
    struct axdrv_driver *driver;
    void *bus_device;      /* bus-specific representation, e.g. pci_device */
    struct axdrv_resource **resources;
    size_t resource_count;
    /* PID holding an exclusive userspace-driver session, 0 if free, -1
       while a kernel driver is claiming/probing the device. */
    int userspace_owner_pid;
    void *driver_data;
    struct axdrv_device *parent;
    struct axdrv_device *next;
};

/* Registry. */
void axdrv_device_register(struct axdrv_device *dev);
void axdrv_device_unregister(struct axdrv_device *dev);
struct axdrv_device *axdrv_device_find_by_id(uint64_t id);

/* Device lifecycle. */
struct axdrv_device *axdrv_device_create(uint64_t id, enum axdrv_bus bus,
                                          void *bus_device);
void axdrv_device_destroy(struct axdrv_device *dev);
void axdrv_device_set_state(struct axdrv_device *dev, enum axdrv_state state);

#endif
