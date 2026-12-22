#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/sched_policy.h"
#include "test_util.h"

/* Host simulation of the §12 build-order checks against the real policy
 * core in kernel/sched_policy.h: RB-tree EEVDF shares, QoS weights, the
 * group hierarchy, slice inheritance, an oracle fuzz of the tree pick
 * against brute-force eligibility, CBS wakeup rules (§5.2), density
 * admission (§5.1) and core-type hysteresis (§10). */

struct sim_thread {
    struct fair_ent ent;
    int qos;
    int group;
    int in_run;
    uint64_t runtime_ns;
};

static struct fair_cpu_state st;
static struct sim_thread th[260];

static struct fair_group_ent *sim_gent(int i)
{
    return fair_group_ent_get(&st, th[i].group, th[i].qos, 1);
}

static void sim_init_thread(int i, int pid, int qos, int group)
{
    memset(&th[i], 0, sizeof(th[i]));
    fair_ent_init(&th[i].ent, 1, sched_qos_slice_ns(qos));
    th[i].ent.ent_id = pid;
    th[i].ent.aux = &th[i];
    th[i].qos = qos;
    th[i].group = group;
    th[i].in_run = 0;
    th[i].runtime_ns = 0;
}

static void sim_insert(int i)
{
    struct fair_group_ent *g = sim_gent(i);
    struct fair_bucket *b = &st.buckets[th[i].qos];
    if (!g->ent.in_tree)
        fair_ent_request_begin(&g->ent);
    if (!b->ent.in_tree)
        fair_ent_request_begin(&b->ent);
    fair_ent_request_begin(&th[i].ent);
    fair_insert_thread_ent(&st, &th[i].ent, g, b);
    th[i].in_run = 1;
}

static void sim_remove(int i)
{
    struct fair_group_ent *g = sim_gent(i);
    struct fair_bucket *b = &st.buckets[th[i].qos];
    fair_remove_thread_ent(&st, &th[i].ent, g, b);
    th[i].in_run = 0;
}

static void sim_charge(int i, uint64_t delta)
{
    struct fair_group_ent *g = sim_gent(i);
    struct fair_bucket *b = &st.buckets[th[i].qos];
    fair_ent_charge_tree(&g->threads, &th[i].ent, delta);
    fair_ent_charge_tree(&b->groups, &g->ent, delta);
    fair_ent_charge_tree(&st.root, &b->ent, delta);
    th[i].runtime_ns += delta;
}

static int sim_pick(void)
{
    struct fair_ent *e = fair_pick_hierarchy(&st, 0, 0);
    if (!e)
        return -1;
    return (int)((struct sim_thread *)e->aux - th);
}

static void sim_run(int nthreads, uint64_t total_ns)
{
    (void)nthreads;
    uint64_t elapsed = 0;
    while (elapsed < total_ns)
    {
        int idx = sim_pick();
        CHECK(idx >= 0);
        if (idx < 0)
            break;
        uint64_t delta = th[idx].ent.slice_ns;
        sim_charge(idx, delta);
        elapsed += delta;
    }
}

static double pct(uint64_t part, uint64_t total)
{
    return total ? 100.0 * (double)part / (double)total : 0.0;
}

static void test_qos_shares(void)
{
    memset(&st, 0, sizeof(st));
    fair_state_init(&st);
    sim_init_thread(0, 1, QOS_DEFAULT, 10);
    sim_init_thread(1, 2, QOS_BACKGROUND, 20);
    sim_insert(0);
    sim_insert(1);
    sim_run(2, 10000000000ULL); /* 10 s */
    double a = pct(th[0].runtime_ns, th[0].runtime_ns + th[1].runtime_ns);
    printf("  Default %.2f%% Background %.2f%% (expect 80/20)\n", a, 100 - a);
    CHECK(a > 78.0 && a < 82.0);

    memset(&st, 0, sizeof(st));
    fair_state_init(&st);
    sim_init_thread(0, 1, QOS_INTERACTIVE, 10);
    sim_init_thread(1, 2, QOS_DEFAULT, 20);
    sim_insert(0);
    sim_insert(1);
    sim_run(2, 10000000000ULL);
    double b = pct(th[0].runtime_ns, th[0].runtime_ns + th[1].runtime_ns);
    printf("  Interactive %.2f%% Default %.2f%% (expect 66.7/33.3)\n", b, 100 - b);
    CHECK(b > 64.7 && b < 68.7);
}

static void test_group_hierarchy(void)
{
    memset(&st, 0, sizeof(st));
    fair_state_init(&st);
    sim_init_thread(0, 1, QOS_DEFAULT, 100);
    sim_init_thread(1, 2, QOS_DEFAULT, 100);
    sim_init_thread(2, 3, QOS_DEFAULT, 200);
    sim_insert(0);
    sim_insert(1);
    sim_insert(2);
    sim_run(3, 10000000000ULL);
    uint64_t ga = th[0].runtime_ns + th[1].runtime_ns;
    uint64_t gb = th[2].runtime_ns;
    double pa = pct(ga, ga + gb);
    double within = pct(th[0].runtime_ns, ga);
    printf("  groupA %.2f%% groupB %.2f%% (expect 50/50); A thread0 %.2f%%\n",
           pa, 100 - pa, within);
    CHECK(pa > 48.0 && pa < 52.0);
    CHECK(within > 48.0 && within < 52.0);
}

static void test_many_threads(void)
{
    /* Beyond the old 128-candidate cap: every thread must be reached. */
    memset(&st, 0, sizeof(st));
    fair_state_init(&st);
    int n = 200;
    for (int i = 0; i < n; i++)
    {
        /* 200 threads in 40 groups (pool holds 64 groups/CPU). */
        sim_init_thread(i, 1000 + i, QOS_DEFAULT, 5000 + (i % 40));
        sim_insert(i);
    }
    sim_run(n, 2000ULL * 3000000ULL);
    int starved = 0;
    for (int i = 0; i < n; i++)
    {
        if (th[i].runtime_ns == 0)
            starved++;
    }
    printf("  %d threads, starved=%d (expect 0)\n", n, starved);
    CHECK_EQ(starved, 0);
}

static void test_slice_inheritance(void)
{
    memset(&st, 0, sizeof(st));
    fair_state_init(&st);
    sim_init_thread(0, 1, QOS_DEFAULT, 100);
    th[0].ent.slice_ns = 12000000;
    sim_init_thread(1, 2, QOS_DEFAULT, 100);
    th[1].ent.slice_ns = 1000000;
    sim_insert(0);
    sim_insert(1);
    int idx = sim_pick();
    CHECK(idx >= 0);
    CHECK_EQ(st.buckets[QOS_DEFAULT].ent.slice_ns, 1000000);
    struct fair_group_ent *g = sim_gent(0);
    CHECK_EQ(g->ent.slice_ns, 1000000);
    printf("  bucket/group inherited slice = 1 ms\n");
}

static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;
static uint64_t rng_next(void)
{
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 0x2545F4914F6CDD1DULL;
}

/* Brute-force oracle: the picked thread's bucket/group/thread chain
 * must be eligible at every level and have the earliest vdeadline
 * among eligible entities at that level. */
static void oracle_check(int picked, int n)
{
    if (picked < 0)
        return;
    int pq = th[picked].qos;
    struct fair_group_ent *pg = sim_gent(picked);
    struct fair_bucket *pb = &st.buckets[pq];

    /* Root level. */
    uint64_t wsum = 0, vsum = 0;
    for (int q = 0; q < QOS_NR; q++)
    {
        if (st.buckets[q].ent.in_tree)
        {
            wsum += sched_qos_weight(q);
            vsum += st.buckets[q].ent.vruntime * sched_qos_weight(q);
        }
    }
    uint64_t vroot = wsum ? vsum / wsum : 0;
    CHECK(pb->ent.vruntime <= vroot);
    for (int q = 0; q < QOS_NR; q++)
    {
        if (st.buckets[q].ent.in_tree &&
            st.buckets[q].ent.vruntime <= vroot)
            CHECK(pb->ent.vdeadline <= st.buckets[q].ent.vdeadline);
    }

    /* Group level within the picked bucket. */
    wsum = 0;
    vsum = 0;
    for (int i = 0; i < FAIR_MAX_GROUPS; i++)
    {
        struct fair_group_ent *g = &st.groups[i];
        if (g->used && g->qos == pq && g->ent.in_tree)
        {
            wsum += g->ent.weight;
            vsum += g->ent.vruntime * g->ent.weight;
        }
    }
    uint64_t vbucket = wsum ? vsum / wsum : 0;
    CHECK(pg->ent.vruntime <= vbucket);
    for (int i = 0; i < FAIR_MAX_GROUPS; i++)
    {
        struct fair_group_ent *g = &st.groups[i];
        if (g->used && g->qos == pq && g->ent.in_tree &&
            g->ent.vruntime <= vbucket)
            CHECK(pg->ent.vdeadline <= g->ent.vdeadline);
    }

    /* Thread level within the picked group. */
    wsum = 0;
    vsum = 0;
    for (int i = 0; i < n; i++)
    {
        if (th[i].in_run && th[i].group == th[picked].group &&
            th[i].qos == pq)
        {
            wsum += 1;
            vsum += th[i].ent.vruntime;
        }
    }
    uint64_t vgroup = wsum ? vsum / wsum : 0;
    CHECK(th[picked].ent.vruntime <= vgroup);
    for (int i = 0; i < n; i++)
    {
        if (th[i].in_run && th[i].group == th[picked].group &&
            th[i].qos == pq && th[i].ent.vruntime <= vgroup)
            CHECK(th[picked].ent.vdeadline <= th[i].ent.vdeadline);
    }
}

/* Full structural invariant: every in-run thread's node sits under its
 * group's threads root, every non-empty group under its bucket root,
 * and all count fields agree with the membership. */
static int inv_bad;
static void inv_check(int n)
{
    if (inv_bad)
        return;
    int per_qos[QOS_NR] = { 0, 0, 0, 0 };
    for (int i = 0; i < n && !inv_bad; i++)
    {
        if (!th[i].in_run)
            continue;
        per_qos[th[i].qos]++;
        struct fair_group_ent *g = sim_gent(i);
        struct rb_node *node = &th[i].ent.node;
        while (node->parent)
            node = node->parent;
        if (!g || node != g->threads.root)
        {
            fprintf(stderr, "INV: thread %d root %p != group root %p\n", i,
                    (void *)node, g ? (void *)g->threads.root : 0);
            inv_bad = 1;
        }
    }
    for (int q = 0; q < QOS_NR && !inv_bad; q++)
    {
        struct fair_bucket *b = &st.buckets[q];
        int gsum = 0;
        for (int i = 0; i < FAIR_MAX_GROUPS; i++)
        {
            struct fair_group_ent *g = &st.groups[i];
            if (g->used && g->qos == q && g->ent.in_tree)
                gsum += g->n_runnable;
        }
        if (per_qos[q] != (int)b->n_runnable || gsum != (int)b->n_runnable ||
            (b->n_runnable > 0) != (b->ent.in_tree != 0))
        {
            fprintf(stderr, "INV: q%d threads=%d nr=%u gsum=%d in_tree=%d\n",
                    q, per_qos[q], b->n_runnable, gsum, b->ent.in_tree);
            inv_bad = 1;
        }
    }
}

static void test_yield_penalty(void)
{
    /* A frequent yielder below the average is lifted to V and stays in
       the tree; the request renews. Above-average yields are untouched. */
    memset(&st, 0, sizeof(st));
    fair_state_init(&st);
    sim_init_thread(0, 1, QOS_DEFAULT, 10);
    sim_init_thread(1, 2, QOS_DEFAULT, 10);
    sim_insert(0);
    sim_insert(1);
    th[0].ent.vruntime = 10;
    th[1].ent.vruntime = 100;
    fair_ent_touch(&th[0].ent);
    fair_ent_touch(&th[1].ent);
    struct fair_group_ent *g = sim_gent(0);
    uint64_t before = g->threads.root->vsum;
    (void)before;
    fair_ent_yield_penalty(&g->threads, &th[0].ent);
    CHECK(th[0].ent.in_tree);
    CHECK(th[0].ent.vruntime >= 55);
    fair_ent_yield_penalty(&g->threads, &th[1].ent);
    CHECK_EQ(th[1].ent.vruntime, 100);
    printf("  yield penalty ok\n");
}

static void test_charge_renewal(void)
{
    /* Kernel-like: one thread/group/bucket, charge exact slices so all
     * three levels renew (erase+reinsert) together, as at boot. */
    memset(&st, 0, sizeof(st));
    fair_state_init(&st);
    sim_init_thread(0, 1, QOS_DEFAULT, 10);
    th[0].ent.slice_ns = 3000000;
    sim_insert(0);
    for (int i = 0; i < 2000; i++)
    {
        sim_charge(0, 3000000);
        inv_check(1);
        if (inv_bad)
            break;
    }
    CHECK(!inv_bad);
    printf("  charge renewal invariant ok\n");
}

static void test_oracle_fuzz(void)
{
    memset(&st, 0, sizeof(st));
    fair_state_init(&st);
    int n = 12;
    static const int qs[12] = { 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 1, 3 };
    static const int gs[12] = { 10, 20, 10, 30, 30, 40, 20, 50, 10, 60, 30, 70 };
    for (int i = 0; i < n; i++)
    {
        sim_init_thread(i, 100 + i, qs[i], gs[i]);
        uint64_t sl = sched_qos_slice_ns(qs[i]);
        if (i % 4 == 0)
            sl = 1000000;
        if (i % 3 == 0)
            sl = 200000;
        th[i].ent.slice_ns = (uint32_t)sl;
        sim_insert(i);
    }
    for (int iter = 0; iter < 1000000; iter++)
    {
        int idx = sim_pick();
        int any = 0;
        for (int i = 0; i < n; i++)
            any |= th[i].in_run;
        if (!any)
        {
            int i = (int)(rng_next() % n);
            sim_insert(i);
            continue;
        }
        CHECK(idx >= 0 && idx < n && th[idx].in_run);
        if (idx < 0 || idx >= n)
            break;
        oracle_check(idx, n);
        inv_check(n);
        if (inv_bad)
            break;
        uint64_t delta = 1 + rng_next() % th[idx].ent.slice_ns;
        sim_charge(idx, delta);
        inv_check(n);
        if (inv_bad)
            break;
        uint64_t op = rng_next() % 100;
        if (op < 3)
        {
            int i = (int)(rng_next() % n);
            if (th[i].in_run && i != idx)
                sim_remove(i);
        }
        else if (op < 6)
        {
            int i = (int)(rng_next() % n);
            if (!th[i].in_run)
            {
                /* Re-enter: fresh request, keep vruntime (lag 0 path
                 * is kernel place(); here just reinsert). */
                fair_ent_request_begin(&th[i].ent);
                sim_insert(i);
            }
        }
    }
    printf("  oracle fuzz 1000000 iters ok\n");
}

static void test_dl_tree_order(void)
{
    struct rb_root tree = { 0 };
    static struct dl_node nodes[3];
    static const uint64_t want[3] = { 10000000, 30000000, 20000000 };
    for (int i = 0; i < 3; i++)
    {
        memset(&nodes[i], 0, sizeof(nodes[i]));
        nodes[i].abs_deadline = want[i];
        nodes[i].aux = (void *)(long)i;
        dl_node_insert(&tree, &nodes[i]);
    }
    struct rb_node *n0 = rb_pick(&tree, ~0ULL, 0, 0);
    CHECK(n0 != 0);
    struct dl_node *d0 =
        (struct dl_node *)((char *)n0 - offsetof(struct dl_node, node));
    CHECK_EQ((long)(long)d0->aux, 0);
    /* Exclude the earliest: next must be the 20 ms node. */
    struct rb_node *excl[1] = { n0 };
    struct rb_node *n1 = rb_pick(&tree, ~0ULL, excl, 1);
    CHECK(n1 != 0);
    struct dl_node *d1 =
        (struct dl_node *)((char *)n1 - offsetof(struct dl_node, node));
    CHECK_EQ((long)(long)d1->aux, 2);
    printf("  dl tree order + exclusion ok\n");
}

static void test_lag_place(void)
{
    uint64_t slice_v = fair_slice_virtual(3000000, 1);
    uint64_t v = 10000000000ULL;
    uint64_t placed = fair_lag_place(v, (int64_t)(slice_v * 10), 4, 1,
                                     3000000, 1);
    CHECK_EQ(v - placed, slice_v);
    uint64_t placed2 = fair_lag_place(v, -800, 4, 1, 3000000, 1);
    CHECK_EQ(placed2 - v, 1000);
    CHECK_EQ(fair_lag_place(0, 500, 0, 1, 3000000, 1), 0);
    printf("  lag scaling/clamp ok\n");
}

static void test_dl_admission(void)
{
    CHECK(!sched_dl_admit_ok(700000, 0, 2000000, 10000000, 1024));
    CHECK(sched_dl_admit_ok(700000, 0, 500000, 10000000, 1024));
    CHECK(!sched_dl_admit_ok(380000, 0, 500000, 10000000, 512));
    CHECK(!sched_dl_admit_ok(0, 450000, 1000000, 10000000, 1024));
    CHECK(!sched_dl_params_valid(3000000, 2000000, 10000000));
    CHECK(sched_dl_params_valid(1000000, 5000000, 10000000));
    printf("  density/app admission ok\n");
}

static void test_dl_cbs_wakeup(void)
{
    struct dl_ent e;
    memset(&e, 0, sizeof(e));
    e.runtime = 1000000;
    e.deadline = 5000000;
    e.period = 10000000;
    e.period_start = 100000000ULL;
    e.abs_deadline = e.period_start + e.deadline;
    e.budget = 200000;

    sched_dl_on_wakeup(&e, e.period_start + 3000000);
    CHECK_EQ(e.budget, 200000);

    e.budget = 900000;
    sched_dl_on_wakeup(&e, e.period_start + 4000000);
    CHECK_EQ(e.budget, 200000);

    e.budget = 0;
    uint64_t now = e.period_start + e.period + 12345;
    sched_dl_on_wakeup(&e, now);
    CHECK_EQ(e.budget, 1000000);
    CHECK_EQ(e.abs_deadline, now + 5000000);

    e.period_start = 200000000ULL;
    e.abs_deadline = e.period_start + 5000000;
    e.budget = 700000;
    sched_dl_on_wakeup(&e, e.period_start + 6000000);
    CHECK_EQ(e.budget, 0);

    e.budget = 0;
    sched_dl_refresh_period(&e, e.period_start + e.period - 1);
    CHECK_EQ(e.budget, 0);
    sched_dl_refresh_period(&e, e.period_start + e.period);
    CHECK_EQ(e.budget, 1000000);
    CHECK_EQ(e.abs_deadline, e.period_start + 5000000);
    printf("  CBS wakeup/refresh rules ok\n");
}

static void test_core_hysteresis(void)
{
    CHECK(sched_util_wants_perf(820));
    CHECK(!sched_util_wants_perf(819));
    CHECK(!sched_util_fits_eff(512, 1024, 512));
    CHECK(sched_util_fits_eff(256, 1024, 512));
    CHECK_EQ(sched_eff_slice_ns(QOS_DEFAULT, 500000, 0), 1000000);
    CHECK_EQ(sched_eff_slice_ns(QOS_DEFAULT, 500000, 1), 3000000);
    CHECK_EQ(sched_eff_slice_ns(QOS_DEFAULT, 9000000, 0), 3000000);
    printf("  util hysteresis + bursty slice ok\n");
}

int main(void)
{
    test_qos_shares();
    test_group_hierarchy();
    test_many_threads();
    test_slice_inheritance();
    test_dl_tree_order();
    test_yield_penalty();
    test_charge_renewal();
    test_oracle_fuzz();
    test_lag_place();
    test_dl_admission();
    test_dl_cbs_wakeup();
    test_core_hysteresis();
    if (g_failures)
    {
        printf("sched_policy_test: %d/%d FAILED\n", g_failures, g_checks);
        return 1;
    }
    printf("sched_policy_test: all %d checks passed\n", g_checks);
    return 0;
}
