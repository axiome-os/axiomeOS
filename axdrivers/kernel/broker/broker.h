#ifndef AXDRV_KERNEL_BROKER_H
#define AXDRV_KERNEL_BROKER_H

#include <stdint.h>
#include <axdrivers/abi.h>

struct axdrv_device;

/* Kernel-private userspace session broker. Handles are opaque and scoped to
   the owning PID. */
int axdrv_session_open(int pid, uint64_t device_id, uint64_t *handle);
int axdrv_session_close(int pid, uint64_t handle);
int axdrv_session_event_wait(int pid, uint64_t handle,
                             struct axdrv_event *event);
int axdrv_session_mmio_map(int pid, uint64_t handle, unsigned int bar,
                           uint64_t offset, uint64_t length, uint64_t virt);
int axdrv_session_mmio_unmap(int pid, uint64_t handle, uint64_t virt);
int axdrv_session_irq_subscribe(int pid, uint64_t handle);
int axdrv_session_irq_unsubscribe(int pid, uint64_t handle);
int axdrv_session_irq_ack(int pid, uint64_t handle);
int axdrv_session_dma_alloc(int pid, uint64_t handle, uint64_t pages,
                            uint64_t user_va, uint64_t *iovm);
int axdrv_session_dma_free(int pid, uint64_t handle, uint64_t user_va);
void axdrv_session_irq_dispatch(unsigned int irq);
int axdrv_session_event_post(struct axdrv_device *dev,
                             const struct axdrv_event *event);
void axdrv_session_close_all(int pid);
void axdrv_session_device_removed(struct axdrv_device *dev);

#endif
