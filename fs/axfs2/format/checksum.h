#ifndef AXFS2_FORMAT_CHECKSUM_H
#define AXFS2_FORMAT_CHECKSUM_H

#include <stdint.h>
#include <stddef.h>

#include "endian.h"

/* CRC-64/XZ parameters (see axiomefs2.md, section 1.4). */
#define AXFS2_CRC64_XZ_POLY_REFLECTED 0xC96C5795D7870F42ULL
#define AXFS2_CRC64_XZ_INIT        0xFFFFFFFFFFFFFFFFULL
#define AXFS2_CRC64_XZ_XOROUT      0xFFFFFFFFFFFFFFFFULL

/* Bytes of a metadata block covered by the block CRC-64. */
#define AXFS2_CHECKSUM_COVERAGE 4088

/* Compute CRC-64/XZ over `len` bytes. */
static inline uint64_t axfs2_crc64(const uint8_t *data, size_t len)
{
    uint64_t crc = AXFS2_CRC64_XZ_INIT;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            uint64_t mask = 0ULL - (crc & 1ULL);
            crc = (crc >> 1) ^ (AXFS2_CRC64_XZ_POLY_REFLECTED & mask);
        }
    }
    return crc ^ AXFS2_CRC64_XZ_XOROUT;
}

/* CRC-64 of a metadata block's first AXFS2_CHECKSUM_COVERAGE bytes. */
static inline uint64_t axfs2_block_checksum(const uint8_t *blk)
{
    return axfs2_crc64(blk, AXFS2_CHECKSUM_COVERAGE);
}

/* Set the block checksum of a 4096-byte metadata block: the CRC-64
   covers bytes [0, 4088) and is stored at offset 4088. */
static inline void axfs2_block_set_checksum(uint8_t *blk)
{
    uint64_t c = axfs2_block_checksum(blk);
    axfs2_store_le64(blk + AXFS2_CHECKSUM_COVERAGE, c);
}

/* Verify the block checksum of a 4096-byte metadata block. */
static inline int axfs2_block_verify(const uint8_t *blk)
{
    return axfs2_load_le64(blk + AXFS2_CHECKSUM_COVERAGE) ==
           axfs2_block_checksum(blk) ? 1 : 0;
}

#endif
