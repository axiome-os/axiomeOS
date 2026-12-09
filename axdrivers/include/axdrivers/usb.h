#ifndef AXDRV_USB_H
#define AXDRV_USB_H

#include <axdrivers/device.h>

/* Bus adapter accessors for USB. The bus representation (the
   kernel's USB bus/device structs) is not part of the public ABI. */

/* Return the bus representation of a USB axdrv_device, or 0 if
   `dev` is not a USB device. */
void *axdrv_usb_bus_device(struct axdrv_device *dev);

#endif
