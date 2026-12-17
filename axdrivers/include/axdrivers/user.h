#ifndef AXDRV_USER_H
#define AXDRV_USER_H

#include <stdint.h>
#include "abi.h"

#define AXDRV_USER_WAIT_FOREVER UINT32_MAX

/* Transport boundary. The first implementation can be synthetic; a later
   kernel-broker transport will implement the same operations using session
   and event syscalls. No kernel pointers cross this interface. */
struct axdrv_user_transport {
    void *context;
    int (*open)(void *context, uint64_t device_id);
    int (*wait)(void *context, struct axdrv_event *event,
                uint32_t timeout_ms);
    void (*close)(void *context);
};

struct axdrv_user_driver_ops {
    int (*start)(void *context, uint64_t device_id);
    int (*event)(void *context, const struct axdrv_event *event);
    void (*stop)(void *context);
};

/* Run one driver session. Returns 0 after a STOP event, or the first negative
   error. The transport is always closed after a successful open; stop() is
   called only if start() succeeded. */
int axdrv_user_run(const struct axdrv_user_transport *transport,
                   const struct axdrv_user_driver_ops *ops,
                   void *driver_context, uint64_t device_id);

/* Open and close a brokered session for an enumerated device. On failure,
   the libc wrappers return -1 and set errno. */
int64_t axdrv_session_open(uint64_t device_id);
int axdrv_session_close(uint64_t session);
int axdrv_session_event_wait(uint64_t session, struct axdrv_event *event);
int axdrv_session_mmio_map(uint64_t session, unsigned int bar, uint64_t offset,
                           uint64_t length, void *address);
int axdrv_session_mmio_unmap(uint64_t session, void *address);
int axdrv_session_irq_subscribe(uint64_t session);
int axdrv_session_irq_unsubscribe(uint64_t session);
/* Call after servicing AXDRV_EVENT_IRQ; the broker keeps the line masked
   until acknowledged to prevent an interrupt storm. */
int axdrv_session_irq_ack(uint64_t session);
/* Brokered DMA: allocate `pages` frames for the session's device,
   map them into `user_va` (must be page aligned and in user space),
   and return the device-visible IOVA. Fails closed (returns -1 and
   sets errno) unless the device has a verified isolated IOMMU
   domain. */
int64_t axdrv_dma_alloc(int64_t session, uint64_t pages, void *user_va);
/* Free a DMA buffer previously mapped at user_va. */
int axdrv_dma_free(int64_t session, void *user_va);

#endif
