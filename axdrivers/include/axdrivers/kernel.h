#ifndef AXDRV_KERNEL_H
#define AXDRV_KERNEL_H

/* Kernel-domain SDK header: the API a .kxt kernel driver includes
   (registration, ids, ops, device model). */

#include <axdrivers/ids.h>
#include <axdrivers/driver.h>
#include <axdrivers/device.h>
#include <axdrivers/pci.h>
#include <axdrivers/usb.h>

/* Define a static struct axdrv_driver.
   _name  = variable name
   _ids   = array of struct axdrv_id
   _id_count = number of entries in _ids
   _ops   = pointer to struct axdrv_driver_ops */
#define AXDRV_KERNEL_DRIVER(_name, _ids, _id_count, _ops)              \
    static struct axdrv_driver _name = {                             \
        .name = #_name,                                             \
        .ids = _ids,                                               \
        .id_count = _id_count,                                     \
        .ops = _ops,                                              \
        .priority = 0                                             \
    }

#endif
