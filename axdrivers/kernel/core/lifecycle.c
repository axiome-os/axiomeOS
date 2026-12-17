#include "axdrv_core.h"
#include "../broker/broker.h"
#include "slab.h"
#include "string.h"

/* Device lifecycle: creation, destruction, state transitions, and the
   driver op dispatch (probe/start/stop/remove/suspend/resume). A NULL
   op callback means "nothing to do". */

struct axdrv_device *axdrv_device_create(uint64_t id, enum axdrv_bus bus,
                                          void *bus_device)
{
    struct axdrv_device *dev = (struct axdrv_device *)kmalloc(sizeof(*dev));
    if (!dev)
        return 0;
    memset(dev, 0, sizeof(*dev));
    dev->id = id;
    dev->bus = bus;
    dev->state = AXDRV_STATE_DISCOVERED;
    dev->bus_device = bus_device;
    axdrv_device_register(dev);
    return dev;
}

void axdrv_device_destroy(struct axdrv_device *dev)
{
    if (!dev)
        return;
    axdrv_session_device_removed(dev);
    if (dev->driver && dev->driver->ops && dev->driver->ops->remove)
        dev->driver->ops->remove(dev);
    /* Release the device's resources (unmap/unregister/free the
       underlying bus resources) before the device is freed. */
    axdrv_device_release_all_resources(dev);
    axdrv_device_unregister(dev);
    kfree(dev);
}

void axdrv_device_set_state(struct axdrv_device *dev, enum axdrv_state state)
{
    if (dev)
        dev->state = state;
}

int axdrv_driver_probe(struct axdrv_driver *drv, struct axdrv_device *dev)
{
    if (!drv || !drv->ops || !drv->ops->probe)
        return 1;
    return drv->ops->probe(dev);
}

int axdrv_driver_start(struct axdrv_driver *drv, struct axdrv_device *dev)
{
    if (!drv || !drv->ops || !drv->ops->start)
        return 1;
    return drv->ops->start(dev);
}

void axdrv_driver_stop(struct axdrv_driver *drv, struct axdrv_device *dev)
{
    if (!drv || !drv->ops || !drv->ops->stop)
        return;
    drv->ops->stop(dev);
}

void axdrv_driver_remove(struct axdrv_driver *drv, struct axdrv_device *dev)
{
    if (!drv || !drv->ops || !drv->ops->remove)
        return;
    drv->ops->remove(dev);
}

int axdrv_driver_suspend(struct axdrv_driver *drv, struct axdrv_device *dev)
{
    if (!drv || !drv->ops || !drv->ops->suspend)
        return 1;
    return drv->ops->suspend(dev);
}

int axdrv_driver_resume(struct axdrv_driver *drv, struct axdrv_device *dev)
{
    if (!drv || !drv->ops || !drv->ops->resume)
        return 1;
    return drv->ops->resume(dev);
}
