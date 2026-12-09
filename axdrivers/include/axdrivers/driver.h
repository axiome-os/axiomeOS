#ifndef AXDRV_DRIVER_H
#define AXDRV_DRIVER_H

#include <stddef.h>
#include "ids.h"

/* Lifecycle states of an axdrv_device. */
enum axdrv_state {
    AXDRV_STATE_DISCOVERED = 0,
    AXDRV_STATE_MATCHED,
    AXDRV_STATE_STARTING,
    AXDRV_STATE_RUNNING,
    AXDRV_STATE_STOPPING,
    AXDRV_STATE_FAILED,
    AXDRV_STATE_REMOVED
};

struct axdrv_device;    /* device.h */

/* Driver operations. Every callback may be NULL; the lifecycle code
   treats a NULL callback as "nothing to do". probe() returns 0 on
   success, negative on failure. */
struct axdrv_driver_ops {
    int (*probe)(struct axdrv_device *dev);
    int (*start)(struct axdrv_device *dev);
    void (*stop)(struct axdrv_device *dev);
    void (*remove)(struct axdrv_device *dev);
    int (*suspend)(struct axdrv_device *dev);
    int (*resume)(struct axdrv_device *dev);
};

struct axdrv_driver {
    const char *name;
    const struct axdrv_id *ids;
    size_t id_count;
    struct axdrv_driver_ops *ops;
    int priority;           /* tie-breaker: higher wins */
    struct axdrv_driver *next;
};

/* Registry. */
void axdrv_driver_register(struct axdrv_driver *d);
void axdrv_driver_unregister(struct axdrv_driver *d);
struct axdrv_driver *axdrv_driver_find(const char *name);

/* Matching: return the best driver whose id matches `id`
   (most specific match wins, then highest priority). NULL if none. */
struct axdrv_driver *axdrv_driver_match(const struct axdrv_id *id);

/* Lifecycle op dispatch. A NULL op callback in the driver's ops
   means "nothing to do". probe() returns 0 on success, negative on
   failure; the others return void. */
int axdrv_driver_probe(struct axdrv_driver *drv, struct axdrv_device *dev);
int axdrv_driver_start(struct axdrv_driver *drv, struct axdrv_device *dev);
void axdrv_driver_stop(struct axdrv_driver *drv, struct axdrv_device *dev);
void axdrv_driver_remove(struct axdrv_driver *drv, struct axdrv_device *dev);
int axdrv_driver_suspend(struct axdrv_driver *drv, struct axdrv_device *dev);
int axdrv_driver_resume(struct axdrv_driver *drv, struct axdrv_device *dev);

#endif
