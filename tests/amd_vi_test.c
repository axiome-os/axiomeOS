#include "test_util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "amd_vi.h"

/* Minimal malloc-backed frame allocator for host tests. */
static void *host_alloc_ctx(void *ctx, uint64_t pages)
{
    (void)ctx;
    size_t bytes = (size_t)pages * 4096;
    return malloc(bytes ? bytes : 1);
}

static void host_free_ctx(void *ctx, void *phys, uint64_t pages)
{
    (void)ctx; (void)pages;
    free(phys);
}

static struct amd_vi_frame_alloc g_host_fa;

static void host_frame_alloc_init(void)
{
    memset(&g_host_fa, 0, sizeof(g_host_fa));
    g_host_fa.alloc = host_alloc_ctx;
    g_host_fa.free = host_free_ctx;
    g_host_fa.ctx = 0;
}

#define CHECK_BIT(v, b) CHECK(((v) & (1ULL << (b))) != 0)

static int test_frame_alloc(void)
{
    uint64_t phys = 0;
    CHECK_EQ(amd_vi_frame_alloc(&g_host_fa, 2, &phys), 0);
    CHECK(phys != 0);
    uint64_t bad = 0;
    CHECK_EQ(amd_vi_frame_alloc(&g_host_fa, 0, &bad), -1);
    return 0;
}

static int test_dte_encode(void)
{
    struct amd_vi_dte dte;
    uint64_t root = 0x100000000ULL;
    amd_vi_dte_encode(&dte, 7, root);
    CHECK_EQ(dte.word[1], 7);
    CHECK_BIT(dte.word[0], 0);  /* V */
    CHECK_BIT(dte.word[0], 1);  /* TV */
    CHECK_EQ((dte.word[0] >> 9) & 7, 4);  /* Mode = 4 (4-level) */
    CHECK_BIT(dte.word[0], 61);  /* IR */
    CHECK_BIT(dte.word[0], 62);  /* IW */
    CHECK_EQ((dte.word[0] & AMD_VI_PTE_ADDR_MASK) >> 12,
             (root >> 12) & 0xFFFFFFFFFFFFULL);
    CHECK_EQ(dte.word[2], 0);
    CHECK_EQ(dte.word[3], 0);
    return 0;
}

static int test_cmd_invalidate_devtab_entry(void)
{
    uint32_t words[AMD_VI_CMD_WORDS];
    amd_vi_cmd_invalidate_devtab_entry(words, 0x1234);
    CHECK_EQ(words[0], 0x1234);
    CHECK_EQ(words[1], 0x20000000ULL);
    CHECK_EQ(words[2], 0);
    CHECK_EQ(words[3], 0);
    return 0;
}

static int test_cmd_invalidate_iommu_pages(void)
{
    uint32_t words[AMD_VI_CMD_WORDS];
    uint64_t addr = 0x12345000ULL;
    amd_vi_cmd_invalidate_iommu_pages(words, 0xABCDEFULL, 3,
                                     addr, 0, 1, 1);
    CHECK_EQ(words[0], 0xABCDEFULL & 0xFFFFFULL);
    CHECK_EQ(words[1], (0x00000003ULL << 28) | 3ULL);
    CHECK_EQ((words[2] & 0xFFFFFFF0ULL),
             ((((addr >> 12) & 0xFFFFFULL) << 12) | 0x3ULL) &
             0xFFFFFFF0ULL);
    CHECK_EQ(words[2] & 0x00000007ULL, 0x3ULL);  /* GN=0, PDE=1, S=1 */
    CHECK_EQ(words[3], addr >> 32);
    /* Full-domain invalidation: GN=0, PDE=1, S=1, Address[63:12]=ones */
    amd_vi_cmd_invalidate_iommu_pages(words, 0, 1,
                                      0x7FFFFFFFFFFFFULL, 0, 1, 1);
    CHECK_EQ((words[2] & 0xFFFFFFF0ULL),
             ((((0x7FFFFFFFFFFFFULL >> 12) & 0xFFFFFULL) << 12) | 0x3ULL) &
             0xFFFFFFF0ULL);
    CHECK_EQ(words[3], 0x7FFFFULL);
    return 0;
}

static int test_cmd_completion_wait(void)
{
    uint32_t words[AMD_VI_CMD_WORDS];
    uint64_t store_addr = 0x100000ULL;
    uint64_t store_data = 0x1122334455667788ULL;
    amd_vi_cmd_completion_wait(words, store_addr, store_data, 1, 0, 1);
    CHECK_EQ(words[0] & 0xFFFFFFF8ULL, store_addr & 0xFFFFFFF8ULL);
    CHECK_EQ(words[0] & 0x7ULL, 0x5ULL);  /* f=1, s=1, i=0 */
    CHECK_EQ(words[1] & 0xF0000000ULL, 0x10000000ULL);
    CHECK_EQ(words[1] & 0xFFFFF, (store_addr >> 32) & 0xFFFFF);
    CHECK_EQ(words[2], store_data & 0xFFFFFFFFULL);
    CHECK_EQ(words[3], store_data >> 32);
    return 0;
}

static int test_identity_page_table(void)
{
    uint64_t root_phys = 0;
    uint64_t *root = amd_vi_alloc_table(&g_host_fa, &root_phys);
    CHECK(root != 0);

    /* Mapping must not fail for a 2 MiB-aligned address (direct leaf
       path) and for a 4 KiB address (child table path). */
    CHECK_EQ(amd_vi_map_identity_page(&g_host_fa, root, 0x200000ULL), 0);
    CHECK_EQ(amd_vi_map_identity_page(&g_host_fa, root, 0x1000ULL), 0);

    /* A fresh (never mapped) root: the level-2 walk with create=0
       must fail. */
    uint64_t fresh_phys = 0;
    uint64_t *fresh = amd_vi_alloc_table(&g_host_fa, &fresh_phys);
    CHECK(fresh != 0);
    uint64_t *none = amd_vi_level2_entry(&g_host_fa, fresh, 0x400000ULL, 0);
    CHECK(none == 0);
    return 0;
}

static int test_map_page(void)
{
    uint64_t root_phys = 0;
    uint64_t *root = amd_vi_alloc_table(&g_host_fa, &root_phys);
    CHECK(root != 0);
    /* Map DVA 0x1000 to SPA 0x9000 (non-identity). */
    CHECK_EQ(amd_vi_map_page(&g_host_fa, root, 0x1000, 0x9000), 0);
    /* Re-mapping the same DVA with a different SPA (other page)
       must fail. */
    CHECK_EQ(amd_vi_map_page(&g_host_fa, root, 0x1000, 0xA000), -1);
    /* Identity mapping of a fresh 2 MiB-aligned address still works. */
    CHECK_EQ(amd_vi_map_identity_page(&g_host_fa, root, 0x200000ULL), 0);
    return 0;
}

int main(void)
{
    host_frame_alloc_init();
    int rc = 0;
    rc |= test_frame_alloc();
    rc |= test_dte_encode();
    rc |= test_cmd_invalidate_devtab_entry();
    rc |= test_cmd_invalidate_iommu_pages();
    rc |= test_cmd_completion_wait();
    rc |= test_identity_page_table();
    rc |= test_map_page();
    TEST_REPORT("amd_vi");
    return rc || g_failures ? 1 : 0;
}
