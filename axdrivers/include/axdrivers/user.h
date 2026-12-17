#ifndef AXDRV_USER_H
#define AXDRV_USER_H

#include <stdint.h>

#define AXDRV_USER_EVENT_STOP 1u
#define AXDRV_USER_WAIT_FOREVER UINT32_MAX

/* Fixed-width event payload shared by the driver runtime and its transport.
   The payload is opaque to the runtime and versioned by the event type. */
struct axdrv_user_event {
    uint32_t type;
    uint32_t size;
    uint64_t data[4];
};

/* Transport boundary. The first implementation can be synthetic; a later
   kernel-broker transport will implement the same operations using session
   and event syscalls. No kernel pointers cross this interface. */
struct axdrv_user_transport {
    void *context;
    int (*open)(void *context, uint64_t device_id);
    int (*wait)(void *context, struct axdrv_user_event *event,
                uint32_t timeout_ms);
    void (*close)(void *context);
};

struct axdrv_user_driver_ops {
    int (*start)(void *context, uint64_t device_id);
    int (*event)(void *context, const struct axdrv_user_event *event);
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

#endif
