#ifndef AXDRV_CORE_H
#define AXDRV_CORE_H

#include <axdrivers/axdrv.h>
#include <axdrivers/resource.h>
#include <stddef.h>
#include <stdint.h>

/* Registry lists (defined in registry.c). */
extern struct axdrv_driver *g_axdrv_drivers;
extern struct axdrv_device *g_axdrv_devices;

/* lifecycle.c */
struct axdrv_device *axdrv_device_create(uint64_t id, enum axdrv_bus bus,
                                          void *bus_device);
void axdrv_device_destroy(struct axdrv_device *dev);
void axdrv_device_set_state(struct axdrv_device *dev, enum axdrv_state state);
int axdrv_driver_probe(struct axdrv_driver *drv, struct axdrv_device *dev);
int axdrv_driver_start(struct axdrv_driver *drv, struct axdrv_device *dev);
void axdrv_driver_stop(struct axdrv_driver *drv, struct axdrv_device *dev);
void axdrv_driver_remove(struct axdrv_driver *drv, struct axdrv_device *dev);
int axdrv_driver_suspend(struct axdrv_driver *drv, struct axdrv_device *dev);
int axdrv_driver_resume(struct axdrv_driver *drv, struct axdrv_device *dev);

#endif
