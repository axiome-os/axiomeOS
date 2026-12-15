#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "signal.h"
#include "time.h"
#include "errno.h"
#include "util.h"

static void usage(void)
{
    puts("Usage: timeout [OPTION] DURATION COMMAND [ARG]...");
    puts("Start COMMAND, and kill it if it is still running after DURATION.");
    puts("");
    puts("  -k, --kill-after=DURATION  also send a KILL signal once");
    puts("                               DURATION has elapsed (default: none)");
    puts("      --preserve-status      exit with the status of COMMAND");
    puts("      --signal=SIG           specify the signal to be sent");
    puts("                               on timeout (default: TERM)");
    puts("      --help                 display this help and exit");
    puts("      --version              output version information and exit");
    puts("");
    puts("DURATION may be a plain number (seconds) or suffixed with s, m, h, d.");
    puts("Exit status: 124 if the command times out (and --preserve-status is");
    puts("not set), 126 if the command cannot be invoked, 127 if not found.");
}

static int sig_from_name(const char *s)
{
    static const struct { const char *name; int sig; } map[] = {
        {"HUP", SIGHUP}, {"INT", SIGINT}, {"QUIT", SIGQUIT}, {"ILL", SIGILL},
        {"TRAP", SIGTRAP}, {"ABRT", SIGABRT}, {"BUS", SIGBUS}, {"FPE", SIGFPE},
        {"KILL", SIGKILL}, {"USR1", SIGUSR1}, {"SEGV", SIGSEGV},
        {"USR2", SIGUSR2}, {"PIPE", SIGPIPE}, {"ALRM", SIGALRM},
        {"TERM", SIGTERM}, {"CHLD", SIGCHLD}, {"CONT", SIGCONT},
        {"STOP", SIGSTOP},
    };
    const char *n = s;
    if (strncmp(n, "SIG", 3) == 0)
        n += 3;
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (strcmp(n, map[i].name) == 0)
            return map[i].sig;
    if (*s >= '0' && *s <= '9')
    {
        int v = atoi(s);
        if (v > 0 && v < NSIG)
            return v;
    }
    return -1;
}

static int parse_duration(const char *s, double *out)
{
    char *end = 0;
    double v = strtod(s, &end);
    if (end == s || v < 0.0)
        return -1;
    double mult = 1.0;
    if (*end == 's' && end[1] == 0) mult = 1.0;
    else if (*end == 'm' && end[1] == 0) mult = 60.0;
    else if (*end == 'h' && end[1] == 0) mult = 3600.0;
    else if (*end == 'd' && end[1] == 0) mult = 86400.0;
    else if (*end != 0) return -1;
    *out = v * mult;
    return 0;
}

static void sleep_poll(void)
{
    struct timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 50000000L;   /* 50 ms */
    nanosleep(&ts, 0);
}

static long long elapsed_ms_since(const struct timeval *start)
{
    struct timeval now;
    gettimeofday(&now, 0);
    long long ms = ((long long)now.tv_sec - (long long)start->tv_sec) * 1000LL +
                   ((long long)now.tv_usec - (long long)start->tv_usec) / 1000;
    return ms;
}

int main(int argc, char **argv)
{
    double duration = -1, kill_after = -1;
    int preserve = 0;
    int sig = SIGTERM;
    int i = 1;
    int end_opts = 0;
    for (; i < argc; i++)
    {
        const char *a = argv[i];
        if (!end_opts && strcmp(a, "--") == 0)
        {
            end_opts = 1;
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] == '-')
        {
            if (strcmp(a, "--help") == 0) { usage(); sys_exit(0); }
            if (strcmp(a, "--version") == 0)
            {
                puts("timeout (axiomeOS) 1.0");
                sys_exit(0);
            }
            if (strcmp(a, "--preserve-status") == 0)
            {
                preserve = 1;
                continue;
            }
            if (strncmp(a, "--kill-after=", 13) == 0)
            {
                if (parse_duration(a + 13, &kill_after) < 0)
                    goto bad_dur;
                continue;
            }
            if (strncmp(a, "--signal=", 9) == 0)
            {
                sig = sig_from_name(a + 9);
                if (sig < 0)
                {
                    fprintf(stderr, "timeout: invalid signal '%s'\n", a + 9);
                    sys_exit(125);
                }
                continue;
            }
            if (strcmp(a, "--kill-after") == 0 && i + 1 < argc)
            {
                if (parse_duration(argv[++i], &kill_after) < 0)
                    goto bad_dur;
                continue;
            }
            if (strcmp(a, "--signal") == 0 && i + 1 < argc)
            {
                sig = sig_from_name(argv[++i]);
                if (sig < 0)
                    sys_exit(125);
                continue;
            }
            fprintf(stderr, "timeout: unrecognized option '%s'\n", a);
            fprintf(stderr, "Try 'timeout --help' for more information.\n");
            sys_exit(125);
        }
        if (!end_opts && a[0] == '-' && a[1] != 0)
        {
            int stop = 0;
            for (int k = 1; a[k] && !stop; k++)
            {
                switch (a[k])
                {
                case 'k':
                    if (a[k + 1] && parse_duration(a + k + 1, &kill_after) < 0)
                        goto bad_dur;
                    else if (!a[k + 1])
                    {
                        if (i + 1 >= argc || parse_duration(argv[++i], &kill_after) < 0)
                            goto bad_dur;
                    }
                    stop = 1;
                    break;
                case 's':
                    if (a[k + 1]) sig = sig_from_name(a + k + 1);
                    else if (i + 1 < argc) sig = sig_from_name(argv[++i]);
                    else sig = -1;
                    if (sig < 0)
                        sys_exit(125);
                    stop = 1;
                    break;
                case 'h': usage(); sys_exit(0);
                default:
                    fprintf(stderr, "timeout: invalid option -- '%c'\n", a[k]);
                    sys_exit(125);
                }
            }
            continue;
        }
        break;
    }
    goto have_cmd;
bad_dur:
    fprintf(stderr, "timeout: invalid time interval '%s'\n", argv[i]);
    sys_exit(125);
have_cmd:
    if (duration < 0)
    {
        if (i >= argc || parse_duration(argv[i], &duration) < 0)
        {
            fprintf(stderr, "timeout: missing operand\n");
            fprintf(stderr, "Try 'timeout --help' for more information.\n");
            sys_exit(125);
        }
        i++;
    }
    if (i >= argc)
    {
        fprintf(stderr, "timeout: missing argument\n");
        fprintf(stderr, "Try 'timeout --help' for more information.\n");
        sys_exit(125);
    }
    char **cmd = argv + i;
    long pid = sys_spawnve(cmd[0], cmd, environ);
    if (pid < 0)
    {
        int e = errno;
        fprintf(stderr, "timeout: failed to run command '%s': %s\n",
                cmd[0], ax_strerror(e));
        sys_exit(e == ENOENT ? 127 : 126);
    }
    struct timeval start;
    gettimeofday(&start, 0);
    long long limit_ms = (long long)(duration * 1000.0);
    long long kill_ms = kill_after >= 0 ? (long long)(kill_after * 1000.0) : -1;
    int timed_out = 0;
    int killed = 0;
    for (;;)
    {
        int st = 0;
        long r = sys_waitpid_nb((int)pid, &st);
        if (r == pid || r > 0)
        {
            if (timed_out && !preserve)
            {
                sys_exit(124);
            }
            sys_exit(st);
        }
        if (r < 0 && errno == ECHILD)
        {
            /* reaped elsewhere / error */
            sys_exit(preserve ? 1 : 124);
        }
        long long el = elapsed_ms_since(&start);
        if (!timed_out && el >= limit_ms)
        {
            timed_out = 1;
            kill((int)pid, sig);
            if (kill_ms == 0)
            {
                kill((int)pid, SIGKILL);
                killed = 1;
            }
        }
        else if (timed_out && !killed && kill_ms > 0 && el >= limit_ms + kill_ms)
        {
            kill((int)pid, SIGKILL);
            killed = 1;
        }
        sleep_poll();
    }
    return 0;
}
