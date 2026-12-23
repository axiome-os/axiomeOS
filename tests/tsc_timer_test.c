#include <stdio.h>
#include "../kernel/tsc_timer.h"
#include "test_util.h"

/* Host checks for the TSC-deadline one-shot state machine
 * (kernel/tsc_timer.h): periodic phase preservation, early-wake arming
 * rules, clamping and the ns -> TSC conversion. QEMU TCG cannot deliver
 * the deadline interrupt (no CPUID feature), so this pure logic is the
 * verifiable part of the path. */

int main(void)
{
    const uint64_t hz = 3600000000ULL;
    const uint64_t per_tick = hz / 1000;

    /* Conversion: 1 ms of TSC, and a sub-ms remainder. */
    CHECK_EQ(tsc_cycles_from_ns(1000000ULL, hz), per_tick);
    CHECK_EQ(tsc_cycles_from_ns(500000ULL, hz), per_tick / 2);
    CHECK_EQ(tsc_cycles_from_ns(0, hz), 0);
    /* 10 s stays exact and inside u64. */
    CHECK_EQ(tsc_cycles_from_ns(10000000000ULL, hz), hz * 10);

    /* Periodic cadence: every tick advances the deadline by one period. */
    struct tsc_timer t = { per_tick, 1000 + per_tick, 0 };
    uint64_t d0 = t.next_deadline;
    for (int i = 0; i < 100; i++)
    {
        uint64_t now = t.next_deadline - 100; /* handler a bit early */
        uint64_t next = tsc_timer_tick(&t, now);
        CHECK_EQ(next, d0 + per_tick * (uint64_t)(i + 1));
    }

    /* A late handler re-bases instead of storming (next in the past). */
    t.next_deadline = 1000;
    uint64_t late_now = 1000 + per_tick * 5;
    uint64_t next = tsc_timer_tick(&t, late_now);
    CHECK_EQ(next, late_now + per_tick);
    CHECK_EQ(t.next_deadline, late_now + per_tick);

    /* Arming rules: only earlier than the periodic tick, earliest wins,
       clamped ahead of now. */
    t.per_tick = per_tick;
    t.next_deadline = 10000000;
    t.oneshot_deadline = 0;
    uint64_t out = 0;
    CHECK(!tsc_timer_arm(&t, 1000, 10000000, &out)); /* == tick: no-op */
    CHECK(!tsc_timer_arm(&t, 1000, 20000000, &out)); /* later: no-op */
    CHECK(tsc_timer_arm(&t, 1000, 5000000, &out));
    CHECK_EQ(out, 5000000);
    CHECK_EQ(t.oneshot_deadline, 5000000);
    CHECK(!tsc_timer_arm(&t, 1000, 6000000, &out));  /* later than armed */
    CHECK(tsc_timer_arm(&t, 1000, 3000000, &out));   /* earlier: re-arm */
    CHECK_EQ(out, 3000000);
    /* In the past: clamped just ahead of now (no earlier wake armed). */
    t.oneshot_deadline = 0;
    CHECK(tsc_timer_arm(&t, 4000000, 3999000, &out));
    CHECK(out >= 4000000 + 1000);
    /* Periodic mode: never arms or ticks the deadline path. */
    struct tsc_timer p = { 0, 0, 0 };
    CHECK(!tsc_timer_arm(&p, 0, 1000, &out));
    CHECK_EQ(tsc_timer_tick(&p, 0), 0);

    /* An early one-shot keeps the periodic phase: the tick handler
       re-arms the unchanged next_deadline. */
    t.per_tick = per_tick;
    t.next_deadline = 20000000;
    t.oneshot_deadline = 15000000;
    uint64_t rearm = tsc_timer_tick(&t, 15000000);
    CHECK_EQ(rearm, 20000000);
    CHECK_EQ(t.next_deadline, 20000000);
    CHECK_EQ(t.oneshot_deadline, 0);
    /* ...and the following periodic tick advances from there. */
    rearm = tsc_timer_tick(&t, 20000000 - 50);
    CHECK_EQ(rearm, 20000000 + per_tick);

    /* Idle defer: push the periodic tick out to the balance cadence.
       Nothing armed yet -> moves and reports the new deadline. */
    t.per_tick = per_tick;
    t.next_deadline = 1000000;
    t.oneshot_deadline = 0;
    uint64_t gap = 4000000;
    CHECK(tsc_timer_idle_defer(&t, 2000000, gap, &out));
    CHECK_EQ(out, 2000000 + gap);
    CHECK_EQ(t.next_deadline, 2000000 + gap);
    /* Already further out: no-op. */
    CHECK(!tsc_timer_idle_defer(&t, 2000000, gap, &out));
    /* A sleeper's early wake is never deferred past. */
    t.next_deadline = 1000000;
    t.oneshot_deadline = 1500000;
    CHECK(!tsc_timer_idle_defer(&t, 2000000, gap, &out));
    CHECK_EQ(t.oneshot_deadline, 1500000);
    /* Periodic mode: no deadline path to defer. */
    CHECK(!tsc_timer_idle_defer(&p, 2000000, gap, &out));

    if (g_failures)
    {
        printf("tsc_timer_test: %d/%d FAILED\n", g_failures, g_checks);
        return 1;
    }
    printf("tsc_timer_test: all %d checks passed\n", g_checks);
    return 0;
}
