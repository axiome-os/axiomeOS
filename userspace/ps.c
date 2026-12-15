#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "getopt.h"

static void usage(void)
{
    puts("Usage: ps [OPTION]...");
    puts("Report process status (all processes by default).");
    puts("");
    puts("  -e, -A, --all        select all processes (the default here)");
    puts("  -p, --pid PIDLIST    select only these pids (comma separated)");
    puts("  -o, --format FORMAT  select output fields (comma separated):");
    puts("                       pid, ppid, state, stat, uid, user, name, comm");
    puts("      --no-headers     do not print a header line");
    puts("      --help           display this help and exit");
    puts("      --version        output version information and exit");
}

static const char *state_word(int s)
{
    switch (s)
    {
    case 0: return "ready";
    case 1: return "run";
    case 2: return "block";
    case 3: return "zomb";
    default: return "?";
    }
}

static char state_char(int s)
{
    switch (s)
    {
    case 0: return 'S';
    case 1: return 'R';
    case 2: return 'D';
    case 3: return 'Z';
    default: return '?';
    }
}

#define MAX_FIELDS 8
#define F_PID 1
#define F_PPID 2
#define F_STATE 4
#define F_STAT 8
#define F_UID 16
#define F_USER 32
#define F_NAME 64

static int field_from_name(const char *s, size_t len)
{
    struct { const char *name; int bit; } map[] = {
        {"pid", F_PID}, {"ppid", F_PPID}, {"state", F_STATE},
        {"stat", F_STAT}, {"uid", F_UID}, {"user", F_USER},
        {"name", F_NAME}, {"comm", F_NAME},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
    {
        size_t nl = strlen(map[i].name);
        if (nl == len && strncmp(s, map[i].name, len) == 0)
            return map[i].bit;
    }
    return 0;
}

static void print_field(int bit, const struct proc_info *p, int last)
{
    char namebuf[64];
    switch (bit)
    {
    case F_PID: printf("%d", p->pid); break;
    case F_PPID: printf("%d", p->parent_pid); break;
    case F_STATE: printf("%s", state_word(p->state)); break;
    case F_STAT: printf("%c", state_char(p->state)); break;
    case F_UID: printf("%d", p->uid); break;
    case F_USER:
        namebuf[0] = 0;
        if (sys_getpwuid((unsigned int)p->uid, namebuf, sizeof(namebuf)) == 0 &&
            namebuf[0])
            printf("%s", namebuf);
        else
            printf("%d", p->uid);
        break;
    case F_NAME: printf("%s", p->name); break;
    }
    if (!last)
        putchar(' ');
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"all", no_argument, 0, 'e'},
        {"pid", required_argument, 0, 'p'},
        {"format", required_argument, 0, 'o'},
        {"no-headers", no_argument, 0, 1001},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int fields[MAX_FIELDS];
    int nfields = 0;
    int headers = 1;
    int pid_filter[64];
    int npids = 0;
    int c;
    while ((c = getopt_long(argc, argv, "eAp:o:", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'e':
        case 'A':
            break;
        case 'p': {
            const char *s = optarg;
            while (*s && npids < 64)
            {
                char *end = 0;
                long v = strtol(s, &end, 10);
                if (end != s)
                {
                    pid_filter[npids++] = (int)v;
                    s = end;
                }
                else
                {
                    fprintf(stderr, "ps: invalid pid '%s'\n", s);
                    sys_exit(1);
                }
                if (*s == ',')
                    s++;
            }
            break;
        }
        case 'o': {
            const char *s = optarg;
            nfields = 0;
            while (*s && nfields < MAX_FIELDS)
            {
                while (*s == ' ' || *s == ',')
                    s++;
                const char *e = s;
                while (*e && *e != ',' && *e != ' ')
                    e++;
                int bit = field_from_name(s, (size_t)(e - s));
                if (!bit)
                {
                    char bad[32];
                    size_t bl = (size_t)(e - s);
                    if (bl > sizeof(bad) - 1) bl = sizeof(bad) - 1;
                    for (size_t k = 0; k < bl; k++) bad[k] = s[k];
                    bad[bl] = 0;
                    fprintf(stderr, "ps: unknown user-defined format specifier \"%s\"\n", bad);
                    sys_exit(1);
                }
                fields[nfields++] = bit;
                s = e;
            }
            break;
        }
        case 1001: headers = 0; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("ps (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'ps --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind < argc)
    {
        fprintf(stderr, "ps: extra operand '%s'\n", argv[optind]);
        fprintf(stderr, "Try 'ps --help' for more information.\n");
        sys_exit(1);
    }
    if (nfields == 0)
    {
        fields[0] = F_PID;
        fields[1] = F_PPID;
        fields[2] = F_STATE;
        fields[3] = F_UID;
        fields[4] = F_NAME;
        nfields = 5;
    }

    struct proc_info procs[64];
    int n = sys_ps(procs, 64);
    if (n < 0)
        n = 0;
    if (headers)
    {
        for (int i = 0; i < nfields; i++)
        {
            const char *h = "?";
            switch (fields[i])
            {
            case F_PID: h = "PID"; break;
            case F_PPID: h = "PPID"; break;
            case F_STATE: h = "STATE"; break;
            case F_STAT: h = "STAT"; break;
            case F_UID: h = "UID"; break;
            case F_USER: h = "USER"; break;
            case F_NAME: h = "NAME"; break;
            }
            fputs(h, stdout);
            putchar(i + 1 < nfields ? ' ' : '\n');
        }
    }
    int rc = 0;
    for (int i = 0; i < n; i++)
    {
        if (npids > 0)
        {
            int ok = 0;
            for (int k = 0; k < npids; k++)
                if (pid_filter[k] == procs[i].pid)
                    ok = 1;
            if (!ok)
                continue;
        }
        for (int k = 0; k < nfields; k++)
            print_field(fields[k], &procs[i], k + 1 == nfields);
        putchar('\n');
    }
    if (npids > 0 && n == 0)
        rc = 1;
    sys_exit(rc);
}
