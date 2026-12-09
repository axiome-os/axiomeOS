#ifndef AXDRV_PCI_H
#define AXDRV_PCI_H

#include <stdint.h>
#include <axdrivers/device.h>

/* Bus adapter accessors for PCI. The bus representation (the
   kernel's struct pci_device) is not part of the public ABI; these
   accessors reach it through void*. */

/* Return the bus representation of a PCI axdrv_device (the kernel's
   struct pci_device), or 0 if `dev` is not a PCI device. */
void *axdrv_pci_bus_device(struct axdrv_device *dev);

/* Device id of a PCI axdrv_device: (vendor_id << 32) | device_id. */
uint64_t axdrv_pci_dev_id(const struct axdrv_device *dev);

#endif
