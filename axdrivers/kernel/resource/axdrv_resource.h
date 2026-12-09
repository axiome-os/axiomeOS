#ifndef AXDRV_RESOURCE_IMPL_H
#define AXDRV_RESOURCE_IMPL_H

/* Internal header for the axdrivers resource manager (kernel domain).

   Includes the public resource API headers. */

#include <axdrivers/resource.h>
#include <axdrivers/mmio.h>
#include <axdrivers/irq.h>
#include <axdrivers/dma.h>

/* resource.c: dispatch a resource release by kind. */
void axdrv_resource_release(struct axdrv_resource *r);

#endif
