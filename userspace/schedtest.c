#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "time.h"
#include "signal.h"
#include "syscall.h"

/* In-OS scheduler checks (synthesis_scheduler.md §12):
 *   schedtest fair    Default vs Background spinners, 3 s window;
 *                     iteration counts should split ~80/20 on 1 CPU.
 *   schedtest equal   two Default spinners; counts should split ~50/50.
 *   schedtest limits  QoS ceiling: Interactive must be refused for a
 *                     normal thread, Background accepted (§7.3).
 *   schedtest dl      deadline reservation smoke test (§5): set,
 *                     spin briefly, clear. Privileged (CAP_RESOURCE).
 */

static volatile unsigned long s_sink;

static uint64_t now_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, 0);
    return (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec;
}

static unsigned long spin_until(uint64_t end_us, const char *label)
{
    unsigned long iters = 0;
    unsigned long acc = 0;
    while (now_us() < end_us)
    {
        for (int i = 0; i < 4096; i++)
        {
            acc += (unsigned long)i * 2654435761UL >> 13;
            iters++;
        }
    }
    s_sink += acc;
    printf("SCHEDTEST %s iters=%lu sink=%lu\n", label, iters, s_sink);
    fflush(stdout);
    return iters;
}

static void write_count(const char *path, unsigned long v)
{
    FILE *f = fopen(path, "w");
    if (f)
    {
        fprintf(f, "%lu\n", v);
        fclose(f);
    }
}

static unsigned long read_count(const char *path)
{
    unsigned long v = 0;
    char buf[32];
    FILE *f = fopen(path, "r");
    if (f)
    {
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = 0;
        for (size_t i = 0; buf[i] >= '0' && buf[i] <= '9'; i++)
            v = v * 10 + (unsigned long)(buf[i] - '0');
    }
    return v;
}


static unsigned long long read_bucket_vr(const char *key)
{
    char buf[4096];
    FILE *f = fopen("/proc/smp", "r");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    char *p = strstr(buf, key);
    if (!p)
        return 0;
    p += strlen(key);
    unsigned long long v = 0;
    while (*p >= '0' && *p <= '9')
    {
        v = v * 10 + (unsigned long long)(*p - '0');
        p++;
    }
    return v;
}

static uint64_t read_count64(const char *path)
{
    return (uint64_t)read_count(path);
}

/* Owner-aware futex lock over a shared word (slow path in the kernel). */
static void ax_lock(volatile int *l)
{
    int me = (int)sys_getpid();
    for (;;)
    {
        if (__sync_bool_compare_and_swap(l, 0, me))
            return;
        sys_futex(FUTEX_LOCK, l);
        /* kernel returns once it owns the word */
        if (*l == me)
            return;
    }
}

static void ax_unlock(volatile int *l)
{
    /* The kernel release also wakes a queued waiter, so it is always
     * taken (the lock fast path above still avoids the syscall). */
    sys_futex(FUTEX_UNLOCK, l);
}

static int wait_child(long pid)
{
    int status = 0;
    return (int)sys_waitpid((int)pid, &status);
}

static int run_pair(int qos_a, const char *label_a, int qos_b,
                    const char *label_b)
{
    long a = sys_fork();
    if (a < 0)
    {
        printf("SCHEDTEST fork A failed\n");
        return 1;
    }
    if (a == 0)
    {
        int rc = sys_setqos(qos_a);
        if (rc != 0)
        {
            printf("SCHEDTEST %s setqos rc=%d\n", label_a, rc);
            fflush(stdout);
        }
        spin_until(now_us() + 3000000ULL, label_a);
        sys_exit(0);
    }
    long b = sys_fork();
    if (b < 0)
    {
        printf("SCHEDTEST fork B failed\n");
        return 1;
    }
    if (b == 0)
    {
        int rc = sys_setqos(qos_b);
        if (rc != 0)
        {
            printf("SCHEDTEST %s setqos rc=%d\n", label_b, rc);
            fflush(stdout);
        }
        spin_until(now_us() + 3000000ULL, label_b);
        sys_exit(0);
    }
    wait_child(a);
    wait_child(b);
    printf("SCHEDTEST pair done\n");
    fflush(stdout);
    return 0;
}

/* Priority-inversion probe (§12 step 3): a Background holder owns a
 * lock, a Utility waiter wants it, and Default hogs load the CPU.
 * use_futex=0: the waiter spins (no donation possible). use_futex=1:
 * the waiter blocks in the owner-aware futex (kernel donates its
 * context to the holder). Returns the waiter's measured latency (ms). */
static unsigned long run_inv(int use_futex)
{
    long id = shm_create(4096);
    if (id < 0)
        return 0;
    volatile int *lock = shm_attach(id);
    volatile unsigned long *lat = (volatile unsigned long *)(lock + 1);
    volatile unsigned long *ready = (volatile unsigned long *)(lock + 2);
    *lock = 0;
    *lat = 0;
    *ready = 0;

    long holder = sys_fork();
    if (holder == 0)
    {
        sys_setqos(AX_QOS_BACKGROUND);
        ax_lock(lock);
        /* Fixed work (wall clock can step under QEMU). */
        volatile unsigned long acc = 0;
        for (unsigned long i = 0; i < 40000000UL; i++)
            acc += i * 2654435761UL >> 13;
        ax_unlock(lock);
        sys_exit(0);
    }
    for (int i = 0; i < 2; i++)
    {
        long hog = sys_fork();
        if (hog == 0)
        {
            volatile unsigned long acc = 0;
            for (unsigned long k = 0; k < 400000000UL; k++)
                acc += (unsigned long)i * 2654435761UL;
            sys_exit(0);
        }
    }
    long waiter = sys_fork();
    if (waiter == 0)
    {
        sys_setqos(AX_QOS_UTILITY);
        usleep(30000); /* let the holder take the lock first */
        uint64_t t0 = now_us();
        if (use_futex)
            ax_lock(lock);
        else
        {
            while (*lock != 0)
                ;
            int me = (int)sys_getpid();
            while (!__sync_bool_compare_and_swap(lock, 0, me))
                ;
        }
        *lat = now_us() - t0;
        ax_unlock(lock);
        sys_exit(0);
    }
    wait_child(holder);
    wait_child(waiter);
    unsigned long v = *lat;
    return v / 1000; /* ms */
}

static int cmp_ul(const void *a, const void *b)
{
    unsigned long x = *(const unsigned long *)a;
    unsigned long y = *(const unsigned long *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

/* Wakeup-to-run latency (§12 measure): sleep 1 ms repeatedly and record
 * the overshoot, for this Interactive thread while other CPUs run work.
 * Reports p50/p99/p99.9 in microseconds. */
static int run_latency(void)
{
    sys_setqos_max((int)sys_getpid(), AX_QOS_INTERACTIVE);
    int rc = sys_setqos(AX_QOS_INTERACTIVE);
    printf("SCHEDTEST latency setqos_rc=%d\n", rc);
    fflush(stdout);
    long hogs[2];
    for (int i = 0; i < 2; i++)
    {
        hogs[i] = sys_fork();
        if (hogs[i] == 0)
        {
            for (;;)
                ;
        }
    }
    enum { N = 200 };
    static unsigned long lat[N];
    for (int i = 0; i < N; i++)
    {
        uint64_t t0 = now_us();
        usleep(1000);
        uint64_t t1 = now_us();
        lat[i] = (t1 > t0 + 1000) ? (t1 - t0 - 1000) : 0;
    }
    /* Stop the load hogs: they never exit on their own. */
    for (int i = 0; i < 2; i++)
    {
        if (hogs[i] > 0)
            kill((int)hogs[i], 9);
    }
    for (int i = 0; i < 2; i++)
    {
        if (hogs[i] > 0)
            sys_waitpid((int)hogs[i], 0);
    }
    qsort(lat, N, sizeof(lat[0]), cmp_ul);
    unsigned long p50 = lat[N / 2];
    unsigned long p99 = lat[N * 99 / 100];
    unsigned long p999 = lat[N * 999 / 1000];
    printf("SCHEDTEST latency p50=%luus p99=%luus p99.9=%luus (target p99 "
           "< 2000us)\n", p50, p99, p999);
    fflush(stdout);
    return p99 < 2000 ? 0 : 1;
}

/* Compositor-like frame loop: every 2 ms do ~work then sleep to the next
 * frame. Reports the achieved frame period distribution - the metric
 * that tracks GUI smoothness. Runs on any kernel (no new syscalls). */
static int run_frameloop(void)
{
    enum { N = 400 };
    static unsigned long periods[N];
    for (int i = 0; i < N; i++)
    {
        uint64_t t0 = now_us();
        volatile unsigned long acc = 0;
        for (unsigned long k = 0; k < 300000UL; k++)
            acc += k * 2654435761UL;
        s_sink += acc;
        uint64_t t1 = now_us();
        uint64_t target = t0 + 2000;
        if (t1 < target)
            usleep((unsigned)(target - t1));
        uint64_t t2 = now_us();
        periods[i] = (unsigned long)(t2 - t0);
    }
    qsort(periods, N, sizeof(periods[0]), cmp_ul);
    printf("SCHEDTEST frameloop period_us p50=%lu p99=%lu max=%lu "
           "(target 2000)\n", periods[N / 2], periods[N * 99 / 100],
           periods[N - 1]);
    fflush(stdout);
    return 0;
}

/* Foreground weighting (§7.2): two same-bucket spinners, one focused.
 * The focused group's weight doubles inside the bucket, so it should get
 * roughly twice the CPU. Each child writes its spin count at exit. */
static int run_fg(void)
{
    long a = sys_fork();
    if (a == 0)
    {
        unsigned long n = spin_until(now_us() + 2000000ULL, "fg-a");
        write_count("sched_fg_a.txt", n);
        sys_exit(0);
    }
    long b = sys_fork();
    if (b == 0)
    {
        unsigned long n = spin_until(now_us() + 2000000ULL, "fg-b");
        write_count("sched_fg_b.txt", n);
        sys_exit(0);
    }
    sys_set_foreground((int)a);
    wait_child(a);
    wait_child(b);
    sys_set_foreground(0);
    unsigned long ca = read_count("sched_fg_a.txt");
    unsigned long cb = read_count("sched_fg_b.txt");
    unsigned long pct = (ca + cb) ? ca * 100 / (ca + cb) : 0;
    printf("SCHEDTEST fg focused_pct=%lu (expect ~67)\n", pct);
    fflush(stdout);
    return (pct >= 57 && pct <= 77) ? 0 : 1;
}

/* Sync IPC smoke (§8): the child receives on a synchronous channel,
 * the parent sends (blocking until consumed) and verifies the echo. */
static int run_ipc_sync(void)
{
    int ch = ipc_create_sync();
    if (ch < 0)
    {
        printf("SCHEDTEST ipcsync create_rc=%d\n", ch);
        return 1;
    }
    long child = sys_fork();
    if (child == 0)
    {
        char buf[64];
        long n = ipc_recv(ch, buf, sizeof(buf) - 1);
        buf[n > 0 ? n : 0] = 0;
        printf("SCHEDTEST ipcsync child got '%s' n=%ld\n", buf, n);
        fflush(stdout);
        sys_exit(n > 0 ? 0 : 1);
    }
    usleep(20000);
    const char *msg = "rendezvous";
    long sn = ipc_send(ch, msg, strlen(msg));
    int status = 0;
    sys_waitpid((int)child, &status);
    printf("SCHEDTEST ipcsync send_n=%ld child_ok=%d\n", sn, status == 0);
    fflush(stdout);
    return (sn > 0 && status == 0) ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        printf("usage: schedtest <fair|equal|limits|dl>\n");
        return 2;
    }
    if (strcmp(argv[1], "fair") == 0)
    {
        /* QoS bucket shares measured from /proc/smp bucket virtual
         * runtimes: bucket runtime = delta_vr * weight / 1024. This
         * attributes CPU by bucket regardless of other threads (the
         * display server etc.) sharing the Default bucket with the
         * test child, which raw iteration counts cannot. Children
         * snapshot their bucket right after setqos so placement jumps
         * are excluded. Default:Background buckets expect ~80:20.
         * Each child starts its own 3 s window (wall clock may step). */
        long a = sys_fork();
        if (a == 0)
        {
            write_count("sched_def_before.txt",
                        (unsigned long)read_bucket_vr("BucketDefaultVr="));
            unsigned long v = spin_until(now_us() + 3000000ULL, "default");
            write_count("sched_default_pair.txt", v);
            sys_exit(0);
        }
        long b = sys_fork();
        if (b == 0)
        {
            int rc = sys_setqos(AX_QOS_BACKGROUND);
            if (rc != 0)
                printf("SCHEDTEST bg setqos rc=%d\n", rc);
            write_count("sched_bg_before.txt",
                        (unsigned long)read_bucket_vr("BucketBackgroundVr="));
            unsigned long v = spin_until(now_us() + 3000000ULL, "background");
            write_count("sched_bg_pair.txt", v);
            sys_exit(0);
        }
        wait_child(a);
        wait_child(b);
        uint64_t def_before = read_count64("sched_def_before.txt");
        uint64_t bg_before = read_count64("sched_bg_before.txt");
        uint64_t def_after = read_bucket_vr("BucketDefaultVr=");
        uint64_t bg_after = read_bucket_vr("BucketBackgroundVr=");
        uint64_t rt_def = (def_after - def_before) * 4 / 1024;
        uint64_t rt_bg = (bg_after - bg_before) / 1024;
        uint64_t pct = (rt_def + rt_bg) ? rt_bg * 100 / (rt_def + rt_bg) : 0;
        printf("SCHEDTEST fair background_pct=%llu (expect ~20)\n",
               (unsigned long long)pct);
        fflush(stdout);
        return pct >= 12 && pct <= 30 ? 0 : 1;
    }
    if (strcmp(argv[1], "equal") == 0)
        return run_pair(AX_QOS_DEFAULT, "equal-a", AX_QOS_DEFAULT,
                        "equal-b");
    if (strcmp(argv[1], "inv") == 0)
    {
        int wins = 0;
        for (int round = 0; round < 3; round++)
        {
            unsigned long spin_ms = run_inv(0);
            unsigned long futex_ms = run_inv(1);
            printf("SCHEDTEST inv round=%d spin_ms=%lu futex_ms=%lu "
                   "(donation wins if futex < spin)\n", round, spin_ms,
                   futex_ms);
            fflush(stdout);
            if (futex_ms < spin_ms)
                wins++;
        }
        printf("SCHEDTEST inv donation_wins=%d/3\n", wins);
        fflush(stdout);
        return wins >= 2 ? 0 : 1;
    }
    if (strcmp(argv[1], "ipcsync") == 0)
        return run_ipc_sync();
    if (strcmp(argv[1], "latency") == 0)
        return run_latency();
    if (strcmp(argv[1], "frameloop") == 0)
        return run_frameloop();
    if (strcmp(argv[1], "fg") == 0)
        return run_fg();
    if (strcmp(argv[1], "limits") == 0)
    {
        int rc_i = sys_setqos(AX_QOS_INTERACTIVE);
        int rc_b = sys_setqos(AX_QOS_BACKGROUND);
        int rc_d = sys_setqos(AX_QOS_DEFAULT);
        printf("SCHEDTEST limits role=%d interactive_rc=%d background_rc=%d "
               "default_rc=%d\n", getrole(), rc_i, rc_b, rc_d);
        fflush(stdout);
        /* Interactive is always above a normal ceiling; Background is
         * always permitted. (Default depends on the ceiling: Utility
         * for the SYSTEM console session, Default after a user login.) */
        (void)rc_d;
        return rc_i < 0 && rc_b == 0 ? 0 : 1;
    }
    if (strcmp(argv[1], "dl") == 0)
    {
        int rc = sys_set_deadline(1000, 5000, 10000);
        printf("SCHEDTEST dl set_rc=%d\n", rc);
        fflush(stdout);
        if (rc == 0)
        {
            spin_until(now_us() + 1000000ULL, "deadline");
            int rc2 = sys_set_deadline(0, 0, 0);
            printf("SCHEDTEST dl clear_rc=%d\n", rc2);
            fflush(stdout);
            return rc2 == 0 ? 0 : 1;
        }
        return 1;
    }
    printf("SCHEDTEST unknown mode %s\n", argv[1]);
    return 2;
}
