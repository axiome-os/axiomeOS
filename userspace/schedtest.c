#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "time.h"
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
