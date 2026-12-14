#include "test_util.h"

#include <stddef.h>
#include <stdint.h>

#include "acpi.h"
#include "acpi_s5.h"

static int test_acpi_fadt_layout(void)
{
    /* GAS is a fixed 12-byte structure. */
    CHECK_EQ(sizeof(struct acpi_generic_address), 12);
    CHECK_EQ(offsetof(struct acpi_generic_address, address), 4);

    /* SDT header is 36 bytes; \_S5_ scanning skips exactly this much. */
    CHECK_EQ(sizeof(struct acpi_sdt_header), 36);

    /* FADT offsets the S5 path depends on (ACPI spec, Table 5-15). */
    CHECK_EQ(offsetof(struct acpi_fadt, dsdt), 40);
    CHECK_EQ(offsetof(struct acpi_fadt, smi_cmd), 48);
    CHECK_EQ(offsetof(struct acpi_fadt, pm1a_cnt_blk), 64);
    CHECK_EQ(offsetof(struct acpi_fadt, pm1b_cnt_blk), 68);
    CHECK_EQ(offsetof(struct acpi_fadt, flags), 112);
    CHECK_EQ(offsetof(struct acpi_fadt, reset_reg), 116);
    CHECK_EQ(offsetof(struct acpi_fadt, reset_value), 128);
    CHECK_EQ(offsetof(struct acpi_fadt, x_firmware_ctrl), 132);
    CHECK_EQ(offsetof(struct acpi_fadt, x_dsdt), 140);
    CHECK_EQ(offsetof(struct acpi_fadt, x_pm1a_cnt_blk), 172);
    CHECK_EQ(offsetof(struct acpi_fadt, x_pm1b_cnt_blk), 184);
    CHECK_EQ(offsetof(struct acpi_fadt, sleep_control_reg), 244);
    CHECK_EQ(offsetof(struct acpi_fadt, sleep_status_reg), 256);

    TEST_REPORT("acpi/fadt-layout");
    return g_failures ? 1 : 0;
}

static int find_s5(const uint8_t *aml, uint32_t len,
                   uint8_t *typa, uint8_t *typb)
{
    return acpi_aml_find_s5(aml, len, typa, typb);
}

static int test_acpi_aml_decode_integer(void)
{
    uint64_t value = 0xFF;
    uint32_t next = 0;

    /* ZeroOp / OneOp carry the value in the opcode itself. */
    {
        const uint8_t aml[] = {0x00, 0x01};
        CHECK_EQ(acpi_aml_decode_integer(aml, sizeof(aml), 0, &value, &next), 0);
        CHECK_EQ(value, 0);
        CHECK_EQ(next, 1);
        CHECK_EQ(acpi_aml_decode_integer(aml, sizeof(aml), 1, &value, &next), 0);
        CHECK_EQ(value, 1);
        CHECK_EQ(next, 2);
    }
    /* Byte/Word/DWord/QWord prefixes are little-endian immediates. */
    {
        const uint8_t aml[] = {0x0A, 0x05,
                               0x0B, 0x06, 0x00,
                               0x0C, 0x07, 0x00, 0x00, 0x00,
                               0x0E, 0x08, 0x00, 0x00, 0x00,
                               0x00, 0x00, 0x00, 0x00};
        CHECK_EQ(acpi_aml_decode_integer(aml, sizeof(aml), 0, &value, &next), 0);
        CHECK_EQ(value, 5);
        CHECK_EQ(next, 2);
        CHECK_EQ(acpi_aml_decode_integer(aml, sizeof(aml), next, &value, &next), 0);
        CHECK_EQ(value, 6);
        CHECK_EQ(next, 5);
        CHECK_EQ(acpi_aml_decode_integer(aml, sizeof(aml), next, &value, &next), 0);
        CHECK_EQ(value, 7);
        CHECK_EQ(acpi_aml_decode_integer(aml, sizeof(aml), next, &value, &next), 0);
        CHECK_EQ(value, 8);
        CHECK_EQ(next, sizeof(aml));
    }
    /* Truncated immediate, non-integer opcode and out-of-range offset. */
    {
        const uint8_t aml[] = {0x0B, 0x01};
        CHECK_EQ(acpi_aml_decode_integer(aml, sizeof(aml), 0, &value, &next), -1);
        CHECK_EQ(acpi_aml_decode_integer(aml, sizeof(aml), 2, &value, &next), -1);
    }
    {
        const uint8_t aml[] = {0x08, 0x5F};   /* NameOp is not an integer */
        CHECK_EQ(acpi_aml_decode_integer(aml, sizeof(aml), 0, &value, &next), -1);
    }
    CHECK_EQ(acpi_aml_decode_integer(NULL, 0, 0, &value, &next), -1);

    TEST_REPORT("acpi/aml-decode-integer");
    return g_failures ? 1 : 0;
}

static int test_acpi_find_s5(void)
{
    uint8_t typa = 0xEE;
    uint8_t typb = 0xEE;

    /* Typical desktop DSDT: Name (_S5_, Package (5, 5, 0, 0)).
       08 '_S5_' 12 <PkgLen=8> <NumElems=4> 0A 05 0A 05 00 00 */
    {
        const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x12, 0x08, 0x04,
                               0x0A, 0x05, 0x0A, 0x05, 0x00, 0x00};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), 0);
        CHECK_EQ(typa, 5);
        CHECK_EQ(typb, 5);
    }
    /* ZeroOp/OneOp elements. */
    {
        const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x12, 0x03, 0x02,
                               0x00, 0x01};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), 0);
        CHECK_EQ(typa, 0);
        CHECK_EQ(typb, 1);
    }
    /* Word/DWord/QWord elements. */
    {
        const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x12, 0x0A, 0x02,
                               0x0B, 0x06, 0x00,
                               0x0C, 0x07, 0x00, 0x00, 0x00};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), 0);
        CHECK_EQ(typa, 6);
        CHECK_EQ(typb, 7);
    }
    {
        const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x12, 0x0D, 0x02,
                               0x0E, 0x03, 0x00, 0x00, 0x00,
                               0x00, 0x00, 0x00, 0x00,
                               0x0A, 0x04};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), 0);
        CHECK_EQ(typa, 3);
        CHECK_EQ(typb, 4);
    }
    /* 1-element legacy packed package: low byte TYPa, next byte TYpb. */
    {
        const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x12, 0x06, 0x01,
                               0x0C, 0x06, 0x05, 0x00, 0x00};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), 0);
        CHECK_EQ(typa, 6);
        CHECK_EQ(typb, 5);
    }
    /* Multi-byte PkgLength: lead byte bits 7:6 = 1 -> one follow byte
       between the lead and NumElements. */
    {
        const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x12,
                               0x40, 0x01,             /* PkgLength (2 bytes) */
                               0x02,                   /* NumElements */
                               0x0A, 0x07, 0x0A, 0x02};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), 0);
        CHECK_EQ(typa, 7);
        CHECK_EQ(typb, 2);
    }
    /* Absolute-root spelling: NameOp '\' "_S5_" ... */
    {
        const uint8_t aml[] = {0x08, '\\', '_', 'S', '5', '_', 0x12,
                               0x04, 0x02, 0x0A, 0x04, 0x0A, 0x06};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), 0);
        CHECK_EQ(typa, 4);
        CHECK_EQ(typb, 6);
    }
    /* A stray "_S5_" (not preceded by NameOp, e.g. inside a string)
       must not shadow the real definition that follows it. */
    {
        const uint8_t aml[] = {'X', '_', 'S', '5', '_', 0x12, 0x04, 0x02,
                               0x0A, 0x01, 0x0A, 0x01,
                               0x08, '_', 'S', '5', '_', 0x12, 0x04, 0x02,
                               0x0A, 0x05, 0x0A, 0x03};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), 0);
        CHECK_EQ(typa, 5);
        CHECK_EQ(typb, 3);
    }
    /* SLP_TYPa out of the 3-bit field -> false positive, keep scanning. */
    {
        const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x12, 0x04, 0x02,
                               0x0A, 0x09, 0x0A, 0x01,
                               0x08, '_', 'S', '5', '_', 0x12, 0x02, 0x01,
                               0x0A, 0x02};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), 0);
        CHECK_EQ(typa, 2);
    }
    /* No definition: Method-shaped _S5_ (0x14, not PackageOp), empty and
       truncated streams, null inputs. */
    {
        const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x14, 0x00};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), -1);
    }
    {
        const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x12};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), -1);
    }
    {
        const uint8_t aml[] = {0x08, '_', 'S', '5', '_', 0x12, 0x02, 0x02,
                               0x0A};
        CHECK_EQ(find_s5(aml, sizeof(aml), &typa, &typb), -1);
    }
    CHECK_EQ(find_s5(NULL, 0, &typa, &typb), -1);
    CHECK_EQ(find_s5((const uint8_t *)"", 0, &typa, &typb), -1);

    TEST_REPORT("acpi/find-s5");
    return g_failures ? 1 : 0;
}

static int test_acpi_pm1_values(void)
{
    /* SLP_TYP=5, SLP_EN=1, SCI_EN preserved from the current value. */
    CHECK_EQ(acpi_pm1_cnt_s5_value(0x0001, 5), 0x3401);
    /* Old SLP_TYP/SLP_EN are replaced, other bits preserved. */
    CHECK_EQ(acpi_pm1_cnt_s5_value(0x3C01, 0), 0x2001);
    CHECK_EQ(acpi_pm1_cnt_s5_value(0xFFFF, 7), 0xFFFF);
    CHECK_EQ(acpi_pm1_cnt_s5_value(0x0000, 3), 0x2C00);
    /* Out-of-range types are masked to the 3-bit field. */
    CHECK_EQ(acpi_pm1_cnt_s5_value(0x0000, 0xFF),
             acpi_pm1_cnt_s5_value(0x0000, 7));

    /* HW-reduced sleep control: SLP_TYP bits 2:4, SLP_EN bit 5. */
    CHECK_EQ(acpi_sleep_control_s5_value(0x00, 5), 0x34);
    CHECK_EQ(acpi_sleep_control_s5_value(0xFF, 5), 0xF7);
    CHECK_EQ(acpi_sleep_control_s5_value(0xC0, 0), 0xE0);

    TEST_REPORT("acpi/pm1-values");
    return g_failures ? 1 : 0;
}

int main(void)
{
    int failures = 0;

    failures += test_acpi_fadt_layout();
    /* Reset the shared counters so each report is per-test. */
    g_checks = 0;
    g_failures = 0;
    failures += test_acpi_aml_decode_integer();
    g_checks = 0;
    g_failures = 0;
    failures += test_acpi_find_s5();
    g_checks = 0;
    g_failures = 0;
    failures += test_acpi_pm1_values();

    return failures ? 1 : 0;
}
