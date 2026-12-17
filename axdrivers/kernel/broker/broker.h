#ifndef AXDRV_KERNEL_BROKER_H
#define AXDRV_KERNEL_BROKER_H

#include <stdint.h>

struct axdrv_device;

/* Kernel-private userspace session broker. Handles are opaque and scoped to
   the owning PID. */
int axdrv_session_open(int pid, uint64_t device_id, uint64_t *handle);
int axdrv_session_close(int pid, uint64_t handle);
void axdrv_session_close_all(int pid);
void axdrv_session_device_removed(struct axdrv_device *dev);

#endif
