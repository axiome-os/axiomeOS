#ifndef AXDRV_IDS_H
#define AXDRV_IDS_H

#include <stdint.h>

/* Which fields of struct axdrv_id participate in matching. Fields not
   selected are ignored (wildcards). */
#define AXDRV_MATCH_NONE     0x00u
#define AXDRV_MATCH_VENDOR    0x01u
#define AXDRV_MATCH_DEVICE    0x02u
#define AXDRV_MATCH_SUBVENDOR 0x04u
#define AXDRV_MATCH_SUBDEVICE 0x08u
#define AXDRV_MATCH_CLASS     0x10u
#define AXDRV_MATCH_SUBCLASS  0x20u
#define AXDRV_MATCH_PROG_IF   0x40u
#define AXDRV_MATCH_ALL       0x7Fu

/* Identity of a device function, bus-specific. For PCI the meaningful
   fields are vendor_id, device_id, class_code, subclass, prog_if. */
struct axdrv_id {
    uint16_t vendor_id;
    uint16_t device_id;
    uint16_t subvendor_id;
    uint16_t subdevice_id;
    uint8_t  class_code;
    uint8_t  subclass;
    uint8_t  prog_if;
    uint32_t match_flags;
};

/* Return 1 if `id` matches `dev`: every field selected by id->match_flags
   must be equal; the rest are ignored. */
int axdrv_id_match(const struct axdrv_id *id, const struct axdrv_id *dev);

/* Number of match flags set: the specificity of an id. A more specific
   id wins over a less specific one. */
uint32_t axdrv_id_specificity(const struct axdrv_id *id);

#endif
