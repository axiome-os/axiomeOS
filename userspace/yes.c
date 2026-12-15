#include "stdio.h"
#include "string.h"
#include "syscall.h"
#include "errno.h"

/* yes: output a line (or the STRINGs joined by spaces) forever.
   Writes use raw write(2) so a closed pipe (yes | head) ends the loop. */
static int write_all(const char *buf, size_t len)
{
    while (len > 0)
    {
        long w = write(1, buf, len);
        if (w < 0)
        {
            if (errno == EINTR)
                continue;
            return -1;
        }
        buf += w;
        len -= (size_t)w;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--help") == 0)
    {
        puts("Usage: yes [STRING]...");
        puts("Repeatedly output a line with all specified STRING(s), or 'y'.");
        puts("");
        puts("      --help     display this help and exit");
        puts("      --version  output version information and exit");
        sys_exit(0);
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0)
    {
        puts("yes (axiomeOS) 1.0");
        sys_exit(0);
    }
    char line[1024];
    size_t o = 0;
    if (argc < 2)
    {
        line[o++] = 'y';
    }
    else
    {
        for (int i = 1; i < argc; i++)
        {
            if (i > 1 && o + 1 < sizeof(line))
                line[o++] = ' ';
            const char *s = argv[i];
            while (*s && o < sizeof(line) - 1)
                line[o++] = *s++;
        }
    }
    line[o++] = '\n';
    for (;;)
    {
        if (write_all(line, o) < 0)
            sys_exit(0);   /* EPIPE etc: downstream is gone */
    }
    return 0;
}
