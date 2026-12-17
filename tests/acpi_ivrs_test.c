#include "test_util.h"

#include <stdarg.h>
#include <stdint.h>
#include <string.h>

#include "acpi.h"

void printk(const char *fmt, ...)
{
    (void)fmt;
}

static void put_u16(uint8_t *p, uint16_t value)
{
    memcpy(p, &value, sizeof(value));
}

static void put_u64(uint8_t *p, uint64_t value)
{
    memcpy(p, &value, sizeof(value));
}

static void finish_ivrs(uint8_t *table, uint32_t length, uint8_t revision)
{
    struct acpi_sdt_header *hdr = (struct acpi_sdt_header *)table;
    hdr->length = length;
    hdr->revision = revision;
    hdr->checksum = 0;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < length; i++)
        sum += table[i];
    hdr->checksum = (uint8_t)(0 - sum);
}

static uint8_t *begin_ivhd(uint8_t *table, uint8_t type, uint16_t segment,
                           uint16_t header_length)
{
    memset(table, 0, 256);
    struct acpi_sdt_header *hdr = (struct acpi_sdt_header *)table;
    memcpy(hdr->signature, "IVRS", 4);
    table[36] = 1; /* IVinfo[EFRSup] */
    uint8_t *ivhd = table + 48;
    ivhd[0] = type;
    put_u16(ivhd + 2, header_length);
    put_u16(ivhd + 4, 0x0100); /* IOMMU requester ID */
    put_u16(ivhd + 6, 0x40);   /* capability offset */
    put_u64(ivhd + 8, 0xFEE00000);
    put_u16(ivhd + 16, segment);
    return ivhd;
}

static int test_ivrs_identity_routes(void)
{
    uint8_t table[256];
    uint8_t *ivhd = begin_ivhd(table, 0x10, 0, 28);
    ivhd[24] = 1; /* all requester IDs */
    finish_ivrs(table, 76, 1);
    acpi_ivrs_init((struct acpi_sdt_header *)table);

    CHECK_EQ(acpi_ivrs_unit_count(), 1);
    int unit = -1;
    uint16_t source = 0;
    int alias = -1;
    CHECK_EQ(acpi_ivrs_resolve(0, 0x1234, &unit, &source, &alias), 0);
    CHECK_EQ(unit, 0);
    CHECK_EQ(source, 0x1234);
    CHECK_EQ(alias, 0);
    CHECK_EQ(acpi_ivrs_source_is_shared(0, unit, source, 0x1234), 0);
    CHECK_EQ(acpi_ivrs_resolve(1, 0x1234, &unit, &source, &alias), -1);

    TEST_REPORT("acpi/ivrs-identity");
    return g_failures ? 1 : 0;
}

static int test_ivrs_alias_routes(void)
{
    uint8_t table[256];
    uint8_t *ivhd = begin_ivhd(table, 0x10, 2, 36);
    /* Select source ID 0123h, then alias 0456h to source 0123h. */
    ivhd[24] = 2;
    put_u16(ivhd + 25, 0x0123);
    ivhd[28] = 0x42;
    put_u16(ivhd + 29, 0x0456);
    put_u16(ivhd + 33, 0x0123);
    finish_ivrs(table, 84, 1);
    acpi_ivrs_init((struct acpi_sdt_header *)table);

    int unit = -1;
    uint16_t source = 0;
    int alias = 0;
    CHECK_EQ(acpi_ivrs_resolve(2, 0x0456, &unit, &source, &alias), 0);
    CHECK_EQ(unit, 0);
    CHECK_EQ(source, 0x0123);
    CHECK_EQ(alias, 1);
    CHECK_EQ(acpi_ivrs_source_is_shared(2, unit, source, 0x0456), 1);

    TEST_REPORT("acpi/ivrs-alias");
    return g_failures ? 1 : 0;
}

static int test_ivrs_range_and_rejection(void)
{
    uint8_t table[256];
    uint8_t *ivhd = begin_ivhd(table, 0x10, 0, 32);
    ivhd[24] = 3; /* range start */
    put_u16(ivhd + 25, 0x1000);
    ivhd[28] = 4; /* range end */
    put_u16(ivhd + 29, 0x10FF);
    finish_ivrs(table, 80, 1);
    acpi_ivrs_init((struct acpi_sdt_header *)table);
    uint16_t source = 0;
    CHECK_EQ(acpi_ivrs_resolve(0, 0x1080, 0, &source, 0), 0);
    CHECK_EQ(source, 0x1080);
    CHECK_EQ(acpi_ivrs_resolve(0, 0x1100, 0, &source, 0), -1);

    /* A range without its required end entry invalidates the whole table. */
    ivhd = begin_ivhd(table, 0x10, 0, 28);
    ivhd[24] = 3;
    put_u16(ivhd + 25, 0x1000);
    finish_ivrs(table, 76, 1);
    acpi_ivrs_init((struct acpi_sdt_header *)table);
    CHECK_EQ(acpi_ivrs_unit_count(), 0);
    CHECK_EQ(acpi_ivrs_resolve(0, 0x1000, 0, &source, 0), -1);

    TEST_REPORT("acpi/ivrs-range-reject");
    return g_failures ? 1 : 0;
}

static int test_ivrs_header_variants(void)
{
    uint8_t table[256];
    uint8_t *ivhd = begin_ivhd(table, 0x11, 0, 44);
    put_u64(ivhd + 24, 0x1122334455667788ULL);
    ivhd[40] = 1;
    finish_ivrs(table, 92, 1);
    acpi_ivrs_init((struct acpi_sdt_header *)table);
    struct acpi_ivrs_unit unit;
    CHECK_EQ(acpi_ivrs_unit_info(0, &unit), 0);
    CHECK_EQ(unit.type, 0x11);
    CHECK_EQ(unit.efr_image, 0x1122334455667788ULL);

    ivhd = begin_ivhd(table, 0x40, 62, 66);
    ivhd[40] = 0xF0; /* ACPI HID entry with a four-byte UID */
    ivhd[41] = 0x34;
    ivhd[42] = 0x12;
    ivhd[60] = 2; /* string UID */
    ivhd[61] = 4;
    ivhd[62] = 'D';
    ivhd[63] = 'E';
    ivhd[64] = 'V';
    ivhd[65] = '0';
    finish_ivrs(table, 114, 2);
    acpi_ivrs_init((struct acpi_sdt_header *)table);
    CHECK_EQ(acpi_ivrs_unit_count(), 1);

    TEST_REPORT("acpi/ivrs-header-variants");
    return g_failures ? 1 : 0;
}

static uint8_t *place_ivhd(uint8_t *ivhd, uint8_t type, uint16_t segment,
                           uint16_t length)
{
    memset(ivhd, 0, length);
    ivhd[0] = type;
    put_u16(ivhd + 2, length);
    put_u16(ivhd + 4, 0x0018); /* IOMMU requester ID */
    put_u16(ivhd + 6, 0x40);   /* capability offset */
    put_u64(ivhd + 8, 0xFED80000);
    put_u16(ivhd + 16, segment);
    return ivhd;
}

static int test_ivrs_duplicate_ivhd(void)
{
    uint8_t table[256];
    memset(table, 0, sizeof(table));
    memcpy(table, "IVRS", 4);
    table[36] = 1; /* IVinfo[EFRSup] */

    /* QEMU describes one IOMMU with both a legacy type 10h IVHD and a
       type 11h IVHD carrying the same device entries. */
    uint8_t *legacy = place_ivhd(table + 48, 0x10, 0, 32);
    legacy[24] = 2;
    put_u16(legacy + 25, 0x0008);
    legacy[28] = 2;
    put_u16(legacy + 29, 0x00FA);

    uint8_t *extended = place_ivhd(table + 80, 0x11, 0, 56);
    put_u64(extended + 24, 0x26ED);
    extended[40] = 2;
    put_u16(extended + 41, 0x0008);
    extended[44] = 2;
    put_u16(extended + 45, 0x00FA);
    extended[48] = 0x48; /* IOAPIC special entry: not a requester route */
    put_u16(extended + 53, 0x00A0);
    extended[55] = 1;

    finish_ivrs(table, 136, 1);
    acpi_ivrs_init((struct acpi_sdt_header *)table);

    struct acpi_ivrs_unit unit;
    uint16_t source = 0;
    int unit_idx = -1;
    int alias = -1;
    CHECK_EQ(acpi_ivrs_unit_count(), 1);
    CHECK_EQ(acpi_ivrs_unit_info(0, &unit), 0);
    CHECK_EQ(unit.type, 0x11);
    CHECK_EQ(unit.efr_image, 0x26ED);
    CHECK_EQ(acpi_ivrs_resolve(0, 0x00FA, &unit_idx, &source, &alias), 0);
    CHECK_EQ(unit_idx, 0);
    CHECK_EQ(source, 0x00FA);
    CHECK_EQ(alias, 0);
    CHECK_EQ(acpi_ivrs_resolve(0, 0x0000, &unit_idx, &source, &alias), -1);

    /* Conflicting routes for the same unit remain ambiguous (fail closed). */
    memset(table, 0, sizeof(table));
    memcpy(table, "IVRS", 4);
    table[36] = 1;
    legacy = place_ivhd(table + 48, 0x10, 0, 28);
    legacy[24] = 2;
    put_u16(legacy + 25, 0x0456);
    extended = place_ivhd(table + 76, 0x11, 0, 48);
    extended[40] = 0x42;
    put_u16(extended + 41, 0x0456);
    put_u16(extended + 45, 0x0123);
    finish_ivrs(table, 124, 1);
    acpi_ivrs_init((struct acpi_sdt_header *)table);
    CHECK_EQ(acpi_ivrs_unit_count(), 1);
    CHECK_EQ(acpi_ivrs_resolve(0, 0x0456, &unit_idx, &source, &alias), -1);

    TEST_REPORT("acpi/ivrs-duplicate-ivhd");
    return g_failures ? 1 : 0;
}

int main(void)
{
    int rc = 0;
    rc |= test_ivrs_identity_routes();
    rc |= test_ivrs_alias_routes();
    rc |= test_ivrs_range_and_rejection();
    rc |= test_ivrs_header_variants();
    rc |= test_ivrs_duplicate_ivhd();
    return rc || g_failures ? 1 : 0;
}
