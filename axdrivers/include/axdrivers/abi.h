#ifndef AXDRV_ABI_H
#define AXDRV_ABI_H

#include <stdint.h>

/* Version of the axdrivers public ABI. A driver built with SDK v1 must
   work with a compatible kernel v1.x. */
#define AXDRV_ABI_VERSION 1

/* Opaque handle types. Fixed-width by design: the ABI must be usable from
   both execution domains without kernel headers. */
typedef uint64_t axdrv_device_id_t;
typedef uint64_t axdrv_resource_handle_t;
typedef uint64_t axdrv_session_t;

/* Header present in every axdrivers image; checked at load. */
struct axdrv_abi_header {
    uint32_t version;
    uint32_t size;
};

#endif
