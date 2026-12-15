#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"
#include "util.h"

/* env: print the environment, or run a command with a modified one.
   Supported: -i/- (clear), -u NAME/--unset=NAME (repeatable),
   -C DIR/--chdir=DIR, --ignore-environment, NAME=value pairs, --. */

static int env_name_eq(const char *entry, const char *name, size_t nl)
{
    return strncmp(entry, name, nl) == 0 && entry[nl] == '=';
}

static void usage(void)
{
    puts("Usage: env [OPTION]... [-] [NAME=VALUE]... [COMMAND [ARG]...]");
    puts("Run a command in a modified environment, or print the environment.");
    puts("");
    puts("  -i, --ignore-environment  start with an empty environment");
    puts("  -u, --unset=NAME          remove NAME from the environment");
    puts("  -C, --chdir=DIR           change to DIR before running COMMAND");
    puts("      --help                display this help and exit");
    puts("      --version             output version information and exit");
}

int main(int argc, char **argv)
{
    /* Manual parse: getopt_long would permute the COMMAND's arguments
       into our option region. env stops at the first non-NAME=value word. */
    char *envp_store[32];
    char assign_store[16][256];
    int nenv = 0;
    int clear_env = 0;
    const char *unset_names[16];
    int nunset = 0;
    const char *chdir_to = 0;
    int i = 1;
    int end_opts = 0;
    for (; i < argc; i++)
    {
        char *a = argv[i];
        if (!end_opts && strcmp(a, "--") == 0)
        {
            end_opts = 1;
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] != 0 && a[1] != '-')
        {
            int stop = 0;
            for (int k = 1; a[k] && !stop; k++)
            {
                switch (a[k])
                {
                case 'i': clear_env = 1; break;
                case 'u':
                    if (a[k + 1])
                    {
                        if (nunset < 16) unset_names[nunset++] = a + k + 1;
                        stop = 1;
                    }
                    else if (i + 1 < argc)
                    {
                        if (nunset < 16) unset_names[nunset++] = argv[++i];
                        stop = 1;
                    }
                    else
                    {
                        fprintf(stderr, "env: option requires an argument -- 'u'\n");
                        sys_exit(1);
                    }
                    break;
                case 'C':
                    if (a[k + 1])
                    {
                        chdir_to = a + k + 1;
                        stop = 1;
                    }
                    else if (i + 1 < argc)
                        chdir_to = argv[++i];
                    else
                    {
                        fprintf(stderr, "env: option requires an argument -- 'C'\n");
                        sys_exit(1);
                    }
                    break;
                default:
                    fprintf(stderr, "env: invalid option -- '%c'\n", a[k]);
                    fprintf(stderr, "Try 'env --help' for more information.\n");
                    sys_exit(1);
                }
            }
            if (stop)
                continue;
            /* a lone "-" means -i (handled below as empty string arg too) */
            continue;
        }
        if (!end_opts && strcmp(a, "-") == 0)
        {
            clear_env = 1;
            continue;
        }
        if (!end_opts && strncmp(a, "--", 2) == 0)
        {
            if (strcmp(a, "--help") == 0 && i == 1) { usage(); sys_exit(0); }
            if (strcmp(a, "--version") == 0 && i == 1)
            {
                puts("env (axiomeOS) 1.0");
                sys_exit(0);
            }
            if (strcmp(a, "--ignore-environment") == 0)
            {
                clear_env = 1;
                continue;
            }
            if (strncmp(a, "--unset=", 8) == 0)
            {
                if (nunset < 16) unset_names[nunset++] = a + 8;
                continue;
            }
            if (strcmp(a, "--unset") == 0 && i + 1 < argc)
            {
                if (nunset < 16) unset_names[nunset++] = argv[++i];
                continue;
            }
            if (strncmp(a, "--chdir=", 8) == 0)
            {
                chdir_to = a + 8;
                continue;
            }
            if (strcmp(a, "--chdir") == 0 && i + 1 < argc)
            {
                chdir_to = argv[++i];
                continue;
            }
            fprintf(stderr, "env: unrecognized option '%s'\n", a);
            fprintf(stderr, "Try 'env --help' for more information.\n");
            sys_exit(1);
        }
        break;
    }

    /* NAME=value pairs */
    char *assigns[16];
    int nassign = 0;
    for (; i < argc; i++)
    {
        char *a = argv[i];
        char *eq = 0;
        for (char *p = a; *p; p++)
            if (*p == '=') { eq = p; break; }
        if (!eq || eq == a)
            break;
        if (nassign < 16)
        {
            size_t l = strlen(a);
            if (l > sizeof(assign_store[nassign]) - 1)
                l = sizeof(assign_store[nassign]) - 1;
            memcpy(assign_store[nassign], a, l);
            assign_store[nassign][l] = 0;
            assigns[nassign] = assign_store[nassign];
            nassign++;
        }
    }

    if (!clear_env && environ)
    {
        for (char **e = environ; *e && nenv < 30; e++)
        {
            int skip = 0;
            for (int u = 0; u < nunset; u++)
                if (env_name_eq(*e, unset_names[u], strlen(unset_names[u])))
                    skip = 1;
            if (!skip)
                envp_store[nenv++] = *e;
        }
    }
    for (int a = 0; a < nassign; a++)
    {
        size_t nl = 0;
        while (assigns[a][nl] && assigns[a][nl] != '=')
            nl++;
        int replaced = 0;
        for (int k = 0; k < nenv; k++)
        {
            if (env_name_eq(envp_store[k], assigns[a], nl))
            {
                envp_store[k] = assigns[a];
                replaced = 1;
                break;
            }
        }
        if (!replaced && nenv < 31)
            envp_store[nenv++] = assigns[a];
    }
    envp_store[nenv] = 0;

    if (i >= argc)
    {
        for (int k = 0; k < nenv; k++)
            puts(envp_store[k]);
        sys_exit(0);
    }
    if (chdir_to && chdir(chdir_to) < 0)
    {
        fprintf(stderr, "env: cannot change directory to '%s': %s\n",
                chdir_to, ax_strerror(errno));
        sys_exit(125);
    }
    long pid = sys_spawnve(argv[i], argv + i, envp_store);
    if (pid < 0)
    {
        int e = errno;
        fprintf(stderr, "env: %s: %s\n", argv[i],
                e == ENOENT ? "No such file or directory" : ax_strerror(e));
        sys_exit(e == ENOENT ? 127 : 126);
    }
    int st = 0;
    sys_waitpid((int)pid, &st);
    sys_exit(st);
    return st;
}
