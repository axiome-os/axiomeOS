#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "syscall.h"
#include "getopt.h"

static void usage(void)
{
    puts("Usage: which [-a] COMMAND...");
    puts("Locate a COMMAND (by searching PATH, then /, /bin, /Binaries).");
    puts("");
    puts("  -a, --all     print all matches in PATH, not just the first");
    puts("      --help    display this help and exit");
    puts("      --version output version information and exit");
}

static int is_executable(const char *path)
{
    struct stat st;
    if (stat(path, &st) < 0)
        return 0;
    if (!S_ISREG(st.st_mode))
        return 0;
    return access(path, X_OK) == 0 && (st.st_mode & 0111) != 0;
}

static int check_one(const char *cmd, int all)
{
    int found = 0;
    if (strchr(cmd, '/'))
    {
        if (is_executable(cmd))
        {
            puts(cmd);
            found = 1;
        }
        return found;
    }
    const char *path_env = getenv("PATH");
    char pathbuf[512];
    if (path_env && path_env[0])
    {
        size_t o = 0;
        while (path_env[o] && o < sizeof(pathbuf) - 1)
        {
            pathbuf[o] = path_env[o];
            o++;
        }
        pathbuf[o] = 0;
        char *save = pathbuf;
        char *dir = pathbuf;
        for (;;)
        {
            char *colon = strchr(dir, ':');
            if (colon) *colon = 0;
            char cand[512];
            size_t co = 0;
            const char *d = dir[0] ? dir : ".";
            while (d[co] && co < sizeof(cand) - 2)
            {
                cand[co] = d[co];
                co++;
            }
            if (co == 0 || cand[co - 1] != '/')
                cand[co++] = '/';
            size_t k = 0;
            while (cmd[k] && co < sizeof(cand) - 1)
                cand[co++] = cmd[k++];
            cand[co] = 0;
            if (is_executable(cand))
            {
                puts(cand);
                found = 1;
                if (!all)
                    return found;
            }
            if (!colon)
                break;
            dir = colon + 1;
            (void)save;
        }
        if (found)
            return found;
    }
    static const char *dirs[] = {"/", "/Binaries", "/bin", 0};
    for (int i = 0; dirs[i]; i++)
    {
        char cand[512];
        size_t o = 0;
        const char *d = dirs[i];
        while (d[o] && o < sizeof(cand) - 2)
        {
            cand[o] = d[o];
            o++;
        }
        if (o == 0 || cand[o - 1] != '/')
            cand[o++] = '/';
        size_t k = 0;
        while (cmd[k] && o < sizeof(cand) - 1)
            cand[o++] = cmd[k++];
        cand[o] = 0;
        if (is_executable(cand))
        {
            puts(cand);
            found = 1;
            if (!all)
                return found;
        }
    }
    return found;
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"all", no_argument, 0, 'a'},
        {"help", no_argument, 0, 'h'},
        {"version", no_argument, 0, 1000},
        {0, 0, 0, 0},
    };
    int all = 0;
    int c;
    while ((c = getopt_long(argc, argv, "a", longopts, 0)) != -1)
    {
        switch (c)
        {
        case 'a': all = 1; break;
        case 'h': usage(); sys_exit(0);
        case 1000: puts("which (axiomeOS) 1.0"); sys_exit(0);
        default:
            fprintf(stderr, "Try 'which --help' for more information.\n");
            sys_exit(1);
        }
    }
    if (optind >= argc)
    {
        fprintf(stderr, "which: missing operand\n");
        fprintf(stderr, "Try 'which --help' for more information.\n");
        sys_exit(1);
    }
    int status = 0;
    for (int i = optind; i < argc; i++)
    {
        if (!check_one(argv[i], all))
            status = 1;
    }
    sys_exit(status);
}
