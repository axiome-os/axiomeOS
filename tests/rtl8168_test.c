/*
 * Host-side unit test for the RTL8168 hardware-independent logic.
 *
 * Compiles the real kernel/modules/rtl8168_hw.c against the pure header
 * (no kernel dependencies), following the axiomeOS test convention.
 */

#include "test_util.h"

#include <stdint.h>
#include <string.h>

#include "rtl8168.h"

static void test_xid_decode(void)
{
    /* TxConfig = XID << 20 with the version bits in [29:20]. The
       reference driver masks with 0xfcf, so IFG bits [25:24] do not
       disturb identification. */
    CHECK_EQ(rtl8168_xid_from_txconfig(0x38000000u), 0x380);
    CHECK_EQ(rtl8168_xid_from_txconfig(0x3C000000u), 0x3C0);
    CHECK_EQ(rtl8168_xid_from_txconfig(0x2C800000u), 0x2C8);
    CHECK_EQ(rtl8168_xid_from_txconfig(0x4C000000u), 0x4C0);
    CHECK_EQ(rtl8168_xid_from_txconfig(0x54100000u), 0x541);
    /* IFG1/IFG0 (bits 25:24) are masked out. */
    CHECK_EQ(rtl8168_xid_from_txconfig(0x3F000000u),
             rtl8168_xid_from_txconfig(0x3C000000u));
}

static void test_identify(void)
{
    struct { uint16_t xid; enum rtl8168_family family; } cases[] = {
        { 0x380, RTL8168_FAMILY_8168B },
        { 0x3C0, RTL8168_FAMILY_8168C },
        { 0x3C9, RTL8168_FAMILY_8168C },
        { 0x280, RTL8168_FAMILY_8168D },
        { 0x28A, RTL8168_FAMILY_8168D },   /* 8168DP */
        { 0x2C8, RTL8168_FAMILY_8168E },   /* 8168E-VL */
        { 0x480, RTL8168_FAMILY_8168F },
        { 0x4C0, RTL8168_FAMILY_8168G },
        { 0x541, RTL8168_FAMILY_8168H },
        { 0x180, RTL8168_FAMILY_8169 },
        { 0x008, RTL8168_FAMILY_8169 },
        { 0x777, RTL8168_FAMILY_UNKNOWN },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        const struct rtl8168_chip_info *c =
            rtl8168_identify((uint32_t)cases[i].xid << 20);
        CHECK(c != NULL);
        CHECK_EQ(c->family, cases[i].family);
    }

    /* Specific quirks are attached to the right revisions. */
    const struct rtl8168_chip_info *dp =
        rtl8168_identify(0x28A00000u);
    CHECK((dp->quirks & RTL8168_QUIRK_MDIO_8168DP) != 0);
    const struct rtl8168_chip_info *d =
        rtl8168_identify(0x28100000u);
    CHECK((d->quirks & RTL8168_QUIRK_PHY_PAGE_RST) != 0);
    const struct rtl8168_chip_info *b =
        rtl8168_identify(0x38000000u);
    CHECK_EQ(b->quirks, 0);
}

static void test_family_caps(void)
{
    /* Only 8168G/H use the OCP MDIO path and the G-era init bits. */
    CHECK_EQ(rtl8168_family_caps(RTL8168_FAMILY_8168B)->mdio_ocp, 0);
    CHECK_EQ(rtl8168_family_caps(RTL8168_FAMILY_8168F)->mdio_ocp, 0);
    CHECK_EQ(rtl8168_family_caps(RTL8168_FAMILY_8168G)->mdio_ocp, 1);
    CHECK_EQ(rtl8168_family_caps(RTL8168_FAMILY_8168H)->mdio_ocp, 1);
    CHECK_EQ(rtl8168_family_caps(RTL8168_FAMILY_8168H)->rxdv_gate_disable, 1);
    CHECK_EQ(rtl8168_family_caps(RTL8168_FAMILY_8168B)->rxdv_gate_disable, 0);
    /* Out-of-range family clamps to the conservative set. */
    CHECK_EQ(rtl8168_family_caps((enum rtl8168_family)99)->mdio_ocp, 0);
}

static void test_rx_config_matrix(void)
{
    /* The RxConfig init value differs per revision; this is the
       "revisions are not identical" check at the table level. */
    uint32_t b = rtl8168_identify(0x38000000u)->rx_config_init;
    uint32_t c = rtl8168_identify(0x3C000000u)->rx_config_init;
    uint32_t g = rtl8168_identify(0x4C000000u)->rx_config_init;

    /* 8168B: legacy FIFO threshold + DMA burst. */
    CHECK_EQ(b, RTL8168_RXCFG_LEGACY);
    /* 8168C: 128-byte interrupts + multi-descriptor + burst. */
    CHECK_EQ(c, RTL8168_RXCFG_BASE | RTL8168_RXCFG_128INT_EN |
                RTL8168_RXCFG_MULTI_EN);
    /* 8168G: adds early-Rx disable. */
    CHECK_EQ(g, RTL8168_RXCFG_BASE | RTL8168_RXCFG_128INT_EN |
                RTL8168_RXCFG_MULTI_EN | RTL8168_RXCFG_EARLY_OFF);
    CHECK_EQ(c & RTL8168_RXCFG_128INT_EN, RTL8168_RXCFG_128INT_EN);
    CHECK_EQ(g & RTL8168_RXCFG_EARLY_OFF, RTL8168_RXCFG_EARLY_OFF);
    CHECK_EQ(b & RTL8168_RXCFG_EARLY_OFF, 0);
    /* FIFO threshold and DMA burst are always programmed. */
    CHECK_EQ(b & RTL8168_RXCFG_FIFO_THRESH, RTL8168_RXCFG_FIFO_THRESH);
    CHECK_EQ(b & RTL8168_RXCFG_DMA_BURST, RTL8168_RXCFG_DMA_BURST);
}

static void test_ring_arithmetic(void)
{
    CHECK_EQ(rtl8168_ring_next(0, 4), 1);
    CHECK_EQ(rtl8168_ring_next(3, 4), 0);
    CHECK_EQ(rtl8168_ring_used(0, 0, 8), 0);
    CHECK_EQ(rtl8168_ring_used(0, 3, 8), 3);
    CHECK_EQ(rtl8168_ring_used(6, 1, 8), 3);
    CHECK_EQ(rtl8168_ring_used(2, 2, 8), 0);
}

/* Simulate the Tx ring producer/consumer policy used by rtl8168_tx /
   rtl_tx_reclaim: one slot is always left free to tell full from empty,
   and the queue is woken once occupancy drops below half. */
static void test_ring_flow_simulation(void)
{
    enum { N = 8 };
    uint32_t head = 0, tail = 0;
    int produced = 0, consumed = 0;

    for (int i = 0; i < N - 1; i++)
    {
        uint32_t next = rtl8168_ring_next(tail, N);
        CHECK(next != head);          /* space available */
        tail = next;
        produced++;
    }
    CHECK_EQ(produced, N - 1);
    /* Ring is now full by the "next == head" rule, yet not empty. */
    CHECK_EQ(rtl8168_ring_next(tail, N), head);
    CHECK(rtl8168_ring_used(head, tail, N) == N - 1);

    /* Consume four entries: occupancy drops to 3, below the half
       threshold the driver uses to wake the queue. */
    for (int i = 0; i < 4; i++)
    {
        CHECK(head != tail);
        head = rtl8168_ring_next(head, N);
        consumed++;
    }
    CHECK_EQ(consumed, 4);
    /* Below half: the driver's wake condition. */
    CHECK(rtl8168_ring_used(head, tail, N) < N / 2);
    /* Space is available again. */
    CHECK(rtl8168_ring_next(tail, N) != head);

    /* Empty ring: head == tail and the used count is zero. */
    while (head != tail)
    {
        head = rtl8168_ring_next(head, N);
    }
    CHECK_EQ(rtl8168_ring_used(head, tail, N), 0);
}

static void test_descriptor_packing(void)
{
    /* Layout is four dwords, 16 bytes (datasheet section 6.1). */
    CHECK_EQ(sizeof(struct rtl8168_desc), 16);
    CHECK_EQ(RTL8168_DESC_SIZE, 16);

    /* Tx: first+last descriptor of a 1514-byte frame at the ring end. */
    uint32_t opts1 = rtl8168_tx_opts1(1514, 1, 1, 1);
    CHECK((opts1 & RTL8168_DESC_OWN) != 0);
    CHECK((opts1 & RTL8168_DESC_FS) != 0);
    CHECK((opts1 & RTL8168_DESC_LS) != 0);
    CHECK((opts1 & RTL8168_DESC_EOR) != 0);
    CHECK_EQ(opts1 & RTL8168_DESC_LEN_MASK, 1514);

    /* Length is truncated to the 16-bit field. */
    CHECK_EQ(rtl8168_tx_opts1(0x1ABCD, 0, 0, 0) & RTL8168_DESC_LEN_MASK,
             0xABCD);

    /* Rx command: OWN + buffer size, EOR only at the end. */
    uint32_t rx = rtl8168_rx_opts1(2048, 0);
    CHECK((rx & RTL8168_DESC_OWN) != 0);
    CHECK_EQ(rx & RTL8168_RX_DESC_BUFSZ_MASK, 2048);
    CHECK_EQ(rx & RTL8168_DESC_EOR, 0);
    CHECK((rtl8168_rx_opts1(2048, 1) & RTL8168_DESC_EOR) != 0);
    /* Buffer size field is 14 bits. */
    CHECK_EQ(rtl8168_rx_opts1(0x1FF8, 0) & RTL8168_RX_DESC_BUFSZ_MASK,
             0x1FF8);
}

static void test_rx_status(void)
{
    /* A good 1518-byte frame (incl. FCS): OWN cleared, FS|LS, no errors. */
    uint32_t st = RTL8168_DESC_FS | RTL8168_DESC_LS | 1518;
    CHECK(!rtl8168_desc_owned(st));
    CHECK(rtl8168_rx_is_complete(st));
    CHECK(!rtl8168_rx_has_error(st));
    CHECK_EQ(rtl8168_rx_frame_len(st), 1518);

    /* Still owned by the NIC. */
    CHECK(rtl8168_desc_owned(st | RTL8168_DESC_OWN));

    /* Error summary, CRC error, runt, watchdog and fragmentation. */
    CHECK(rtl8168_rx_has_error(RTL8168_DESC_FS | RTL8168_DESC_LS |
                               RTL8168_RXSTAT_RES));
    CHECK(rtl8168_rx_has_error(RTL8168_DESC_FS | RTL8168_DESC_LS |
                               RTL8168_RXSTAT_CRC));
    CHECK(rtl8168_rx_has_error(RTL8168_DESC_FS | RTL8168_DESC_LS |
                               RTL8168_RXSTAT_RUNT));
    CHECK(rtl8168_rx_has_error(RTL8168_DESC_FS | RTL8168_DESC_LS |
                               RTL8168_RXSTAT_RWT));
    CHECK(!rtl8168_rx_is_complete(RTL8168_DESC_FS | 60));
    CHECK(!rtl8168_rx_is_complete(RTL8168_DESC_LS | 60));
}

static void test_mac_validation(void)
{
    const uint8_t good[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
    const uint8_t zero[6] = { 0, 0, 0, 0, 0, 0 };
    const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    const uint8_t mcast[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x01 };

    CHECK(rtl8168_mac_is_valid(good));
    CHECK(!rtl8168_mac_is_valid(zero));
    CHECK(!rtl8168_mac_is_valid(bcast));
    CHECK(!rtl8168_mac_is_valid(mcast));
    CHECK(!rtl8168_mac_is_valid(NULL));
}

static void test_dma_validation(void)
{
    CHECK(rtl8168_dma_addr_ok(0x1000, 0));
    CHECK(rtl8168_dma_addr_ok(0xFFFFFFFFull, 0));
    CHECK(!rtl8168_dma_addr_ok(0x100000000ull, 0));
    CHECK(rtl8168_dma_addr_ok(0x100000000ull, 1));
    CHECK(!rtl8168_dma_addr_ok(0, 1));   /* NULL is never a valid DMA address */
}

static void test_register_map(void)
{
    /* Offsets from the RTL8111B/RTL8168B Registers Datasheet section 2.1
       (and the RTL8169SC table). A typo here would silently program the
       wrong register, so pin the documented values. */
    CHECK_EQ(RTL8168_REG_MAC0, 0x00);
    CHECK_EQ(RTL8168_REG_MAC4, 0x04);
    CHECK_EQ(RTL8168_REG_MAR0, 0x08);
    CHECK_EQ(RTL8168_REG_DTCCR, 0x10);
    CHECK_EQ(RTL8168_REG_TNPDS, 0x20);
    CHECK_EQ(RTL8168_REG_THPDS, 0x28);
    CHECK_EQ(RTL8168_REG_CHIPCMD, 0x37);
    CHECK_EQ(RTL8168_REG_TPPOLL, 0x38);
    CHECK_EQ(RTL8168_REG_IMR, 0x3c);
    CHECK_EQ(RTL8168_REG_ISR, 0x3e);
    CHECK_EQ(RTL8168_REG_TCR, 0x40);
    CHECK_EQ(RTL8168_REG_RCR, 0x44);
    CHECK_EQ(RTL8168_REG_9346CR, 0x50);
    CHECK_EQ(RTL8168_REG_CONFIG0, 0x51);
    CHECK_EQ(RTL8168_REG_CONFIG5, 0x56);
    CHECK_EQ(RTL8168_REG_PHYAR, 0x60);
    CHECK_EQ(RTL8168_REG_PHYSTATUS, 0x6c);
    CHECK_EQ(RTL8168_REG_RMS, 0xda);
    CHECK_EQ(RTL8168_REG_CPLUSCMD, 0xe0);
    CHECK_EQ(RTL8168_REG_RDSAR, 0xe4);
    CHECK_EQ(RTL8168_REG_MTPS, 0xec);

    /* Interrupt bits (datasheet table 6). */
    CHECK_EQ(RTL8168_INT_ROK, 0x0001);
    CHECK_EQ(RTL8168_INT_RER, 0x0002);
    CHECK_EQ(RTL8168_INT_TOK, 0x0004);
    CHECK_EQ(RTL8168_INT_TER, 0x0008);
    CHECK_EQ(RTL8168_INT_RDU, 0x0010);
    CHECK_EQ(RTL8168_INT_LINKCHG, 0x0020);
    CHECK_EQ(RTL8168_INT_FOVW, 0x0040);
    CHECK_EQ(RTL8168_INT_TDU, 0x0080);
    CHECK_EQ(RTL8168_INT_SWINT, 0x0100);

    /* Command and poll bits. */
    CHECK_EQ(RTL8168_CHIPCMD_RST, 0x10);
    CHECK_EQ(RTL8168_CHIPCMD_RE, 0x08);
    CHECK_EQ(RTL8168_CHIPCMD_TE, 0x04);
    CHECK_EQ(RTL8168_TPPOLL_NPQ, 0x40);
    CHECK_EQ(RTL8168_TPPOLL_HPQ, 0x80);
}

int main(void)
{
    test_register_map();
    test_xid_decode();
    test_identify();
    test_family_caps();
    test_rx_config_matrix();
    test_ring_arithmetic();
    test_ring_flow_simulation();
    test_descriptor_packing();
    test_rx_status();
    test_mac_validation();
    test_dma_validation();
    TEST_REPORT("kernel/rtl8168");
}
