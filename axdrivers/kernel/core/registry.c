#include "axdrv_core.h"
#include "slab.h"
#include "string.h"

/* Driver + device registries for the axdrivers core.
   Registration bumps a reference count; unregister drops it. The
   object is detached from the registry by unregister (Phase 1);
   refcount bookkeeping is kept so later deregistrations stay
   consistent. */

struct axdrv_driver *g_axdrv_drivers;
struct axdrv_device *g_axdrv_devices;

/* ---- reference counting (side table; the public structs must keep
       a fixed layout) ---- */

struct axdrv_refcnt {
    void *obj;
    int count;
    struct axdrv_refcnt *next;
};
static struct axdrv_refcnt *g_axdrv_refcnts;

static struct axdrv_refcnt *refcnt_find(void *obj)
{
    for (struct axdrv_refcnt *r = g_axdrv_refcnts; r; r = r->next)
        if (r->obj == obj)
            return r;
    return 0;
}

static struct axdrv_refcnt *refcnt_get(void *obj)
{
    struct axdrv_refcnt *r = refcnt_find(obj);
    if (r)
        return r;
    r = (struct axdrv_refcnt *)kmalloc(sizeof(*r));
    if (!r)
        return 0;
    r->obj = obj;
    r->count = 0;
    r->next = g_axdrv_refcnts;
    g_axdrv_refcnts = r;
    return r;
}

static void refcnt_bump(void *obj)
{
    struct axdrv_refcnt *r = refcnt_get(obj);
    if (r)
        r->count++;
}

static void refcnt_drop(void *obj)
{
    struct axdrv_refcnt *r = refcnt_find(obj);
    if (!r)
        return;
    r->count--;
    if (r->count > 0)
        return;
    /* Last reference gone: unlink and free the bookkeeping. */
    struct axdrv_refcnt **pp = &g_axdrv_refcnts;
    while (*pp)
    {
        if ((*pp)->obj == obj)
        {
            *pp = (*pp)->next;
            break;
        }
        pp = &(*pp)->next;
    }
    kfree(r);
}

/* ---------------------------------------------------------------- *
 * Driver registry
 * ---------------------------------------------------------------- */

void axdrv_driver_register(struct axdrv_driver *d)
{
    d->next = g_axdrv_drivers;
    g_axdrv_drivers = d;
    refcnt_bump(d);
}

void axdrv_driver_unregister(struct axdrv_driver *d)
{
    if (!d)
        return;
    /* Devices owned by the driver are destroyed first (their
       remove op runs through axdrv_device_destroy). */
    struct axdrv_device *dd = g_axdrv_devices;
    while (dd)
    {
        struct axdrv_device *next = dd->next;
        if (dd->driver == d)
            axdrv_device_destroy(dd);
        dd = next;
    }
    if (d == g_axdrv_drivers)
    {
        g_axdrv_drivers = d->next;
        d->next = 0;
    }
    else
    {
        for (struct axdrv_driver *p = g_axdrv_drivers; p && p->next; p = p->next)
        {
            if (p->next == d)
            {
                p->next = d->next;
                d->next = 0;
                break;
            }
        }
    }
    refcnt_drop(d);
}

struct axdrv_driver *axdrv_driver_find(const char *name)
{
    for (struct axdrv_driver *d = g_axdrv_drivers; d; d = d->next)
        if (strcmp(d->name, name) == 0)
            return d;
    return 0;
}

/* ---------------------------------------------------------------- *
 * Device registry
 * ---------------------------------------------------------------- */

void axdrv_device_register(struct axdrv_device *dev)
{
    dev->next = g_axdrv_devices;
    g_axdrv_devices = dev;
    refcnt_bump(dev);
}

void axdrv_device_unregister(struct axdrv_device *dev)
{
    if (dev == g_axdrv_devices)
    {
        g_axdrv_devices = dev->next;
        dev->next = 0;
    }
    else
    {
        for (struct axdrv_device *p = g_axdrv_devices; p && p->next; p = p->next)
        {
            if (p->next == dev)
            {
                p->next = dev->next;
                dev->next = 0;
                break;
            }
        }
    }
    refcnt_drop(dev);
}

struct axdrv_device *axdrv_device_find_by_id(uint64_t id)
{
    for (struct axdrv_device *d = g_axdrv_devices; d; d = d->next)
        if (d->id == id)
            return d;
    return 0;
}
