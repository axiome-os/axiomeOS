#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "time.h"
#include "utime.h"
#include "util.h"

static int opt_nocreate = 0;   /* -c / --no-create */
static int opt_atime_only = 0;
static int opt_mtime_only = 0;
static long long opt_time = -1;   /* -d/-t value, or -1 = now */

/* civil date -> days since epoch (Howard Hinnant's algorithm) */
static long long days_from_civil(long long y, int m, int d)
{
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    unsigned long long yoe = (unsigned long long)(y - era * 400);
    unsigned long long doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    unsigned long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

static long long civil_to_epoch(int y, int mo, int d, int h, int mi, int s)
{
    return days_from_civil(y, mo, d) * 86400LL + h * 3600LL + mi * 60LL + s;
}

/* Parse "-d" date forms: @EPOCH, "YYYY-MM-DD [HH:MM[:SS]]", "YYYYMMDDHHMMSS". */
static int parse_d_date(const char *s, long long *out)
{
    if (s[0] == '@')
    {
        char *end = 0;
        long long v = strtoll(s + 1, &end, 10);
        if (end == s + 1 || *end != 0)
            return -1;
        *out = v;
        return 0;
    }
    int y, mo, d, h = 0, mi = 0, sec = 0;
    {
        /* "YYYY-MM-DD[ HH:MM[:SS]]" via manual strtol cursor */
        const char *p = s;
        char *end = 0;
        long v;
        v = strtol(p, &end, 10);
        if (end == p) goto not_iso;
        y = (int)v;
        p = end;
        if (*p != '-') goto not_iso;
        v = strtol(p + 1, &end, 10);
        if (end == p + 1) goto not_iso;
        mo = (int)v;
        p = end;
        if (*p != '-') goto not_iso;
        v = strtol(p + 1, &end, 10);
        if (end == p + 1) goto not_iso;
        d = (int)v;
        p = end;
        if (*p == ' ' || *p == 'T')
        {
            const char *q = p + 1;
            v = strtol(q, &end, 10);
            if (end != q)
            {
                h = (int)v;
                q = end;
                if (*q == ':')
                {
                    v = strtol(q + 1, &end, 10);
                    if (end != q + 1)
                    {
                        mi = (int)v;
                        q = end;
                        if (*q == ':')
                        {
                            v = strtol(q + 1, &end, 10);
                            if (end != q + 1)
                                sec = (int)v;
                        }
                    }
                }
            }
        }
        *out = civil_to_epoch(y, mo, d, h, mi, sec);
        return 0;
    }
not_iso:
    ;
    /* YYYYMMDDHHMMSS / YYYYMMDDHHMM */
    if (strlen(s) >= 12)
    {
        char buf[16];
        size_t l = strlen(s) < 15 ? strlen(s) : 14;
        memcpy(buf, s, l);
        buf[l] = 0;
        y = atoi(buf);
        mo = atoi(buf + 4);
        d = atoi(buf + 6);
        h = atoi(buf + 8);
        mi = atoi(buf + 10);
        sec = l >= 14 ? atoi(buf + 12) : 0;
        *out = civil_to_epoch(y, mo, d, h, mi, sec);
        return 0;
    }
    return -1;
}

/* Parse "-t" time forms: [[CC]YY]MMDDhhmm[.ss] */
static int parse_t_time(const char *s, long long *out)
{
    char core[16];
    size_t o = 0;
    for (size_t i = 0; s[i] && o < sizeof(core) - 1; i++)
        if (s[i] != '.')
            core[o++] = s[i];
    core[o] = 0;
    const char *sec_part = strchr(s, '.');
    int sec = sec_part ? atoi(sec_part + 1) : 0;
    size_t l = strlen(core);
    int y, mo = 0, d = 0, h = 0, mi = 0;
    if (l == 8)
    {
        /* MMDDhhmm: year = current year */
        time_t now = time(0);
        struct tm *tm = localtime(&now);
        y = tm ? tm->tm_year + 1900 : 1970;
        mo = atoi(core);
        d = atoi(core + 2);
        h = atoi(core + 4);
        mi = atoi(core + 6);
    }
    else if (l == 10)
    {
        y = atoi(core);
        if (y < 100)
            y += 2000;
        mo = atoi(core + 2);
        d = atoi(core + 4);
        h = atoi(core + 6);
        mi = atoi(core + 8);
    }
    else if (l == 12)
    {
        y = atoi(core);
        mo = atoi(core + 4);
        d = atoi(core + 6);
        h = atoi(core + 8);
        mi = atoi(core + 10);
    }
    else
        return -1;
    *out = civil_to_epoch(y, mo, d, h, mi, sec);
    return 0;
}

static void usage(void)
{
    puts("Usage: touch [OPTION]... FILE...");
    puts("Update the access and modification times of each FILE to the"
         " current time.");
    puts("If the FILE does not exist, it is created empty.");
    puts("");
    puts("  -a, --time=atime     change only the access time");
    puts("  -c, --no-create      do not create any files");
    puts("  -d, --date=DATE      use DATE instead of the current time");
    puts("                       (@EPOCH or 'YYYY-MM-DD [HH:MM[:SS]]')");
    puts("  -m, --time=mtime     change only the modification time");
    puts("  -r, --reference=FILE use the times of FILE");
    puts("  -t, --time=STAMP     use [[CC]YY]MMDDhhmm[.ss]");
    puts("      --help           display this help and exit");
}

int main(int argc, char **argv)
{
    const char *files[256];
    int nfiles = 0;
    int end_opts = 0;

    for (int i = 1; i < argc; i++)
    {
        const char *a = argv[i];
        if (!end_opts && a[0] == '-' && a[1] == '-' && a[2] == 0)
        {
            end_opts = 1;
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] == '-' && a[2] != 0)
        {
            const char *opt = a + 2;
            if (strcmp(opt, "no-create") == 0) { opt_nocreate = 1; continue; }
            if (strcmp(opt, "help") == 0) { usage(); sys_exit(0); }
            if (strcmp(opt, "atime") == 0) { opt_atime_only = 1; continue; }
            if (strcmp(opt, "mtime") == 0) { opt_mtime_only = 1; continue; }
            if (strncmp(opt, "time=atime", 10) == 0) { opt_atime_only = 1; continue; }
            if (strncmp(opt, "time=mtime", 10) == 0) { opt_mtime_only = 1; continue; }
            if (strncmp(opt, "date=", 5) == 0)
            {
                if (parse_d_date(opt + 5, &opt_time) < 0)
                {
                    fprintf(stderr, "touch: invalid date '%s'\n", opt + 5);
                    sys_exit(1);
                }
                continue;
            }
            if (strncmp(opt, "reference=", 10) == 0)
            {
                struct stat ref;
                if (stat(opt + 10, &ref) < 0)
                {
                    fprintf(stderr, "touch: cannot stat '%s': %s\n",
                            opt + 10, ax_strerror(errno));
                    sys_exit(1);
                }
                /* times are applied per-file below via utime() */
                long long at = ref.st_atime, mt = ref.st_mtime;
                const char *files2[1];
                (void)files2;
                /* stash into globals via opt_time encoding: use -r handled
                   by setting both times through a marker file list below */
                /* Simplest: remember by touching immediately is wrong if
                   files come later; store in file-scope via static vars. */
                extern long long g_ref_atime, g_ref_mtime;
                g_ref_atime = at;
                g_ref_mtime = mt;
                opt_time = -2;   /* reference mode */
                continue;
            }
            fprintf(stderr, "touch: unrecognized option '%s'\n", a);
            sys_exit(1);
        }
        if (!end_opts && a[0] == '-' && a[1] != 0)
        {
            int stop = 0;
            for (const char *p = a + 1; *p && !stop; p++)
            {
                switch (*p)
                {
                case 'a': opt_atime_only = 1; break;
                case 'm': opt_mtime_only = 1; break;
                case 'c': opt_nocreate = 1; break;
                case 'd': case 't': case 'r': {
                    const char *val = 0;
                    if (p[1])
                    {
                        val = p + 1;
                        stop = 1;
                    }
                    else if (i + 1 < argc)
                        val = argv[++i];
                    else
                    {
                        fprintf(stderr, "touch: option requires an argument -- '%c'\n", *p);
                        sys_exit(1);
                    }
                    if (*p == 'd')
                    {
                        if (parse_d_date(val, &opt_time) < 0)
                        {
                            fprintf(stderr, "touch: invalid date '%s'\n", val);
                            sys_exit(1);
                        }
                    }
                    else if (*p == 't')
                    {
                        if (parse_t_time(val, &opt_time) < 0)
                        {
                            fprintf(stderr, "touch: invalid time stamp '%s'\n", val);
                            sys_exit(1);
                        }
                    }
                    else
                    {
                        struct stat ref;
                        if (stat(val, &ref) < 0)
                        {
                            fprintf(stderr, "touch: cannot stat '%s': %s\n",
                                    val, ax_strerror(errno));
                            sys_exit(1);
                        }
                        extern long long g_ref_atime, g_ref_mtime;
                        g_ref_atime = ref.st_atime;
                        g_ref_mtime = ref.st_mtime;
                        opt_time = -2;
                    }
                    stop = 1;
                    break;
                }
                default:
                    fprintf(stderr, "touch: invalid option -- '%c'\n", *p);
                    fprintf(stderr, "Try 'touch --help' for more information.\n");
                    sys_exit(1);
                }
            }
            continue;
        }
        if (nfiles < (int)(sizeof(files) / sizeof(files[0])))
            files[nfiles++] = a;
    }

    if (nfiles == 0)
    {
        fprintf(stderr, "touch: missing operand\n");
        fprintf(stderr, "Try 'touch --help' for more information.\n");
        sys_exit(1);
    }

    int st = 0;
    long long now_ll = (long long)time(0);
    for (int i = 0; i < nfiles; i++)
    {
        const char *fn = files[i];
        struct stat sb;
        if (stat(fn, &sb) != 0)
        {
            if (errno != ENOENT)
            {
                fprintf(stderr, "touch: cannot touch '%s': %s\n",
                        fn, ax_strerror(errno));
                st = 1;
                continue;
            }
            if (opt_nocreate)
                continue;
            int fd = open(fn, O_CREAT | O_WRONLY);
            if (fd < 0)
            {
                fprintf(stderr, "touch: cannot touch '%s': %s\n",
                        fn, ax_strerror(errno));
                st = 1;
                continue;
            }
            close(fd);
            if (stat(fn, &sb) != 0)
                continue;
        }
        long long atime = sb.st_atime, mtime = sb.st_mtime;
        extern long long g_ref_atime, g_ref_mtime;
        if (opt_time == -2)
        {
            atime = g_ref_atime;
            mtime = g_ref_mtime;
        }
        else if (opt_time >= 0)
        {
            atime = opt_time;
            mtime = opt_time;
        }
        else
        {
            atime = now_ll;
            mtime = now_ll;
        }
        if (opt_atime_only)
            mtime = -2;   /* sys_utime: -2 = leave unchanged */
        if (opt_mtime_only)
            atime = -2;
        if (sys_utime(fn, atime, mtime) < 0)
        {
            fprintf(stderr, "touch: cannot touch '%s': %s\n",
                    fn, ax_strerror(errno));
            st = 1;
        }
    }
    sys_exit(st);
    return st;
}

long long g_ref_atime = 0;
long long g_ref_mtime = 0;
