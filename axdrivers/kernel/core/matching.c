#include "axdrv_core.h"

/* ID matching: a driver id matches a device id if every field selected
   by id->match_flags is equal. */

int axdrv_id_match(const struct axdrv_id *id, const struct axdrv_id *dev)
{
    if (id->match_flags & AXDRV_MATCH_VENDOR)
        if (id->vendor_id != dev->vendor_id)
            return 0;
    if (id->match_flags & AXDRV_MATCH_DEVICE)
        if (id->device_id != dev->device_id)
            return 0;
    if (id->match_flags & AXDRV_MATCH_SUBVENDOR)
        if (id->subvendor_id != dev->subvendor_id)
            return 0;
    if (id->match_flags & AXDRV_MATCH_SUBDEVICE)
        if (id->subdevice_id != dev->subdevice_id)
            return 0;
    if (id->match_flags & AXDRV_MATCH_CLASS)
        if (id->class_code != dev->class_code)
            return 0;
    if (id->match_flags & AXDRV_MATCH_SUBCLASS)
        if (id->subclass != dev->subclass)
            return 0;
    if (id->match_flags & AXDRV_MATCH_PROG_IF)
        if (id->prog_if != dev->prog_if)
            return 0;
    return 1;
}

uint32_t axdrv_id_specificity(const struct axdrv_id *id)
{
    uint32_t n = 0;
    if (id->match_flags & AXDRV_MATCH_VENDOR) n++;
    if (id->match_flags & AXDRV_MATCH_DEVICE) n++;
    if (id->match_flags & AXDRV_MATCH_SUBVENDOR) n++;
    if (id->match_flags & AXDRV_MATCH_SUBDEVICE) n++;
    if (id->match_flags & AXDRV_MATCH_CLASS) n++;
    if (id->match_flags & AXDRV_MATCH_SUBCLASS) n++;
    if (id->match_flags & AXDRV_MATCH_PROG_IF) n++;
    return n;
}

/* Best match: the driver with the most specific matching id; ties are
   broken by driver priority. */
struct axdrv_driver *axdrv_driver_match(const struct axdrv_id *id)
{
    struct axdrv_driver *best = 0;
    uint32_t best_spec = 0;
    int best_prio = 0;

    for (struct axdrv_driver *d = g_axdrv_drivers; d; d = d->next)
    {
        for (size_t i = 0; i < d->id_count; i++)
        {
            if (!axdrv_id_match(&d->ids[i], id))
                continue;
            uint32_t spec = axdrv_id_specificity(&d->ids[i]);
            if (!best || spec > best_spec ||
                (spec == best_spec && d->priority > best_prio))
            {
                best = d;
                best_spec = spec;
                best_prio = d->priority;
            }
        }
    }
    return best;
}
