#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/sched_policy.h"
#include "test_util.h"

/* Host simulation of the §12 build-order checks against the real policy
 * core in kernel/sched_policy.h: flat EEVDF shares, QoS weights, the
 * group hierarchy, slice inheritance, lag placement, CBS wakeup rules
 * (§5.2), density admission (§5.1) and core-type hysteresis (§10). */

struct sim_thread {
    struct fair_ent ent;
    struct sched_cand cand;
    uint64_t runtime_ns;
};

static struct fair_cpu_state st;
static struct sim_thread th[8];

static void sim_init_thread(int i, int pid, int cls, int qos, int group)
{
    memset(&th[i], 0, sizeof(th[i]));
    fair_ent_init(&th[i].ent, 1, sched_qos_slice_ns(qos));
    fair_ent_request_begin(&th[i].ent);
    th[i].cand.id = pid;
    th[i].cand.cls = cls;
    th[i].cand.qos = qos;
    th[i].cand.group_id = group;
    th[i].cand.group_weight = 1;
    th[i].cand.ent = &th[i].ent;
    th[i].cand.aux = &th[i];
    th[i].runtime_ns = 0;
}

/* Charge one full slice of the picked thread at every level, the same
 * way sched.c charges thread + group + bucket entities. */
static void sim_charge_pick(int idx, int n)
{
    struct sched_cand *c = &th[idx].cand;
    uint64_t delta = c->ent->slice_ns ? c->ent->slice_ns : sched_qos_slice_ns(c->qos);
    int slot = fair_group_ent_get(&st, c->group_id, c->qos, 1);
    fair_ent_charge(c->ent, delta);
    fair_ent_charge(&st.groups[slot].ent, delta);
    fair_ent_charge(&st.bucket[c->qos], delta);
    th[idx].runtime_ns += delta;
    (void)n;
}

static void sim_run(int nthreads, uint64_t total_ns)
{
    uint64_t elapsed = 0;
    while (elapsed < total_ns)
    {
        int idx = fair_pick(&st, st.cands, nthreads);
        CHECK(idx >= 0);
        struct sched_cand *c = &th[idx].cand;
        uint64_t delta = c->ent->slice_ns ? c->ent->slice_ns
                                          : sched_qos_slice_ns(c->qos);
        sim_charge_pick(idx, nthreads);
        elapsed += delta;
    }
}

static void sim_build_cands(int nthreads)
{
    for (int i = 0; i < nthreads; i++)
        st.cands[i] = th[i].cand;
}

static double pct(uint64_t part, uint64_t total)
{
    return total ? 100.0 * (double)part / (double)total : 0.0;
}

static void test_qos_shares(void)
{
    /* Default (w4) vs Background (w1): §6.2 splits 80/20. */
    memset(&st, 0, sizeof(st));
    sim_init_thread(0, 1, SCHED_CLASS_FAIR, QOS_DEFAULT, 10);
    sim_init_thread(1, 2, SCHED_CLASS_FAIR, QOS_BACKGROUND, 20);
    sim_build_cands(2);
    sim_run(2, 10000000000ULL); /* 10 s */
    double a = pct(th[0].runtime_ns, th[0].runtime_ns + th[1].runtime_ns);
    printf("  Default %.2f%% Background %.2f%% (expect 80/20)\n", a, 100 - a);
    CHECK(a > 78.0 && a < 82.0);

    /* Interactive (w8) vs Default (w4): 66.7/33.3. */
    memset(&st, 0, sizeof(st));
    sim_init_thread(0, 1, SCHED_CLASS_FAIR, QOS_INTERACTIVE, 10);
    sim_init_thread(1, 2, SCHED_CLASS_FAIR, QOS_DEFAULT, 20);
    sim_build_cands(2);
    sim_run(2, 10000000000ULL);
    double b = pct(th[0].runtime_ns, th[0].runtime_ns + th[1].runtime_ns);
    printf("  Interactive %.2f%% Default %.2f%% (expect 66.7/33.3)\n", b, 100 - b);
    CHECK(b > 64.7 && b < 68.7);
}

static void test_group_hierarchy(void)
{
    /* Group A has 2 threads, group B 1 thread, same QoS: groups split
     * 50/50 regardless of thread count (§6.1); A's threads share. */
    memset(&st, 0, sizeof(st));
    sim_init_thread(0, 1, SCHED_CLASS_FAIR, QOS_DEFAULT, 100);
    sim_init_thread(1, 2, SCHED_CLASS_FAIR, QOS_DEFAULT, 100);
    sim_init_thread(2, 3, SCHED_CLASS_FAIR, QOS_DEFAULT, 200);
    sim_build_cands(3);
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

static void test_slice_inheritance(void)
{
    /* A group with a 1 ms thread inherits the shortest slice upward:
     * after a pick the bucket and group entities carry slice 1 ms. */
    memset(&st, 0, sizeof(st));
    sim_init_thread(0, 1, SCHED_CLASS_FAIR, QOS_DEFAULT, 100);
    th[0].ent.slice_ns = 12000000; /* 12 ms thread */
    sim_init_thread(1, 2, SCHED_CLASS_FAIR, QOS_DEFAULT, 100);
    th[1].ent.slice_ns = 1000000; /* 1 ms thread */
    fair_ent_request_begin(&th[0].ent);
    fair_ent_request_begin(&th[1].ent);
    sim_build_cands(2);
    int idx = fair_pick(&st, st.cands, 2);
    CHECK(idx >= 0);
    CHECK_EQ(st.bucket[QOS_DEFAULT].slice_ns, 1000000);
    int slot = fair_group_ent_get(&st, 100, QOS_DEFAULT, 0);
    CHECK(slot >= 0);
    CHECK_EQ(st.groups[slot].ent.slice_ns, 1000000);
    printf("  bucket/group inherited slice = 1 ms\n");
}

static void test_deadline_pick(void)
{
    /* Deadline beats Fair; throttled (budget 0) deadline is skipped. */
    memset(&st, 0, sizeof(st));
    sim_init_thread(0, 1, SCHED_CLASS_FAIR, QOS_INTERACTIVE, 10);
    sim_init_thread(1, 2, SCHED_CLASS_DEADLINE, QOS_DEFAULT, 20);
    th[1].cand.abs_deadline = 5000000;
    th[1].cand.budget = 1000000;
    sim_build_cands(2);
    CHECK_EQ(fair_pick(&st, st.cands, 2), 1);
    st.cands[1].budget = 0;
    CHECK_EQ(fair_pick(&st, st.cands, 2), 0);
    printf("  deadline priority + throttle skip ok\n");
}

static void test_lag_place(void)
{
    /* Credit clamped to about one slice (§6.4). */
    uint64_t slice_v = fair_slice_virtual(3000000, 1);
    uint64_t v = 10000000000ULL;
    uint64_t placed = fair_lag_place(v, (int64_t)(slice_v * 10), 4, 1,
                                     3000000, 1);
    CHECK_EQ(v - placed, slice_v);
    /* Debt preserved and scaled by (W + w) / W. */
    uint64_t placed2 = fair_lag_place(v, -800, 4, 1, 3000000, 1);
    CHECK_EQ(placed2 - v, 1000);
    /* Sleeping holder of credit at V=0 never underflows. */
    CHECK_EQ(fair_lag_place(0, 500, 0, 1, 3000000, 1), 0);
    printf("  lag scaling/clamp ok\n");
}

static void test_dl_admission(void)
{
    /* Density: existing 0.70 + 0.20 > 0.80 rejected; +0.05 accepted. */
    CHECK(!sched_dl_admit_ok(700000, 0, 2000000, 10000000, 1024));
    CHECK(sched_dl_admit_ok(700000, 0, 500000, 10000000, 1024));
    /* Half-speed core halves the budget. */
    CHECK(!sched_dl_admit_ok(380000, 0, 500000, 10000000, 512));
    /* Per-application cap 0.50 (§7.3). */
    CHECK(!sched_dl_admit_ok(0, 450000, 1000000, 10000000, 1024));
    /* Parameter validation Q <= D <= T. */
    CHECK(!sched_dl_params_valid(3000000, 2000000, 10000000));
    CHECK(sched_dl_params_valid(1000000, 5000000, 10000000));
    printf("  density/app admission ok\n");
}

static void test_dl_cbs_wakeup(void)
{
    struct dl_ent e;
    memset(&e, 0, sizeof(e));
    e.runtime = 1000000;   /* Q = 1 ms */
    e.deadline = 5000000;  /* D = 5 ms */
    e.period = 10000000;   /* T = 10 ms */
    e.period_start = 100000000ULL;
    e.abs_deadline = e.period_start + e.deadline;
    e.budget = 200000;

    /* Wake before deadline: budget cut to (D_rem)*Q/D = 2ms*1/5=400us
     * would raise the ceiling, so a remaining 200us stays. */
    sched_dl_on_wakeup(&e, e.period_start + 3000000);
    CHECK_EQ(e.budget, 200000);

    /* Wake before deadline with excess budget: cut to remaining share
     * (1 ms left * 1/5 = 200 us). */
    e.budget = 900000;
    sched_dl_on_wakeup(&e, e.period_start + 4000000);
    CHECK_EQ(e.budget, 200000);

    /* Wake after deadline, next period begun: full budget, now + D. */
    e.budget = 0;
    uint64_t now = e.period_start + e.period + 12345;
    sched_dl_on_wakeup(&e, now);
    CHECK_EQ(e.budget, 1000000);
    CHECK_EQ(e.abs_deadline, now + 5000000);

    /* Wake after deadline but before next period: waits (budget 0). */
    e.period_start = 200000000ULL;
    e.abs_deadline = e.period_start + 5000000;
    e.budget = 700000;
    sched_dl_on_wakeup(&e, e.period_start + 6000000);
    CHECK_EQ(e.budget, 0);

    /* Period refresh replenishes at the boundary only. */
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
    /* 50% of a 1024 core fits <60% of a 512 core? 0.5*1024/512=1.0 no. */
    CHECK(!sched_util_fits_eff(512, 1024, 512));
    /* 25% of the big core = 50% of the small one: fits. */
    CHECK(sched_util_fits_eff(256, 1024, 512));
    /* Bursty slice: untagged short-burst thread shrinks to 1 ms floor,
     * weight untouched; tagged keeps the QoS slice. */
    CHECK_EQ(sched_eff_slice_ns(QOS_DEFAULT, 500000, 0), 1000000);
    CHECK_EQ(sched_eff_slice_ns(QOS_DEFAULT, 500000, 1), 3000000);
    CHECK_EQ(sched_eff_slice_ns(QOS_DEFAULT, 9000000, 0), 3000000);
    printf("  util hysteresis + bursty slice ok\n");
}

int main(void)
{
    test_qos_shares();
    test_group_hierarchy();
    test_slice_inheritance();
    test_deadline_pick();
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
