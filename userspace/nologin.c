#include "stdio.h"
#include "string.h"
#include "syscall.h"

/* nologin: shell for accounts that must never log in interactively
   (the guest/system entries in /etc/passwd point here). */
int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--help") == 0)
    {
        puts("Usage: nologin");
        puts("Refuse the login and exit.");
        puts("");
        puts("      --help     display this help and exit");
        puts("      --version  output version information and exit");
        sys_exit(0);
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0)
    {
        puts("nologin (axiomeOS) 1.0");
        sys_exit(0);
    }
    fprintf(stderr, "This account is currently not available.\n");
    sys_exit(1);
    return 1;
}
