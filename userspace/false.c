#include "stdio.h"
#include "string.h"
#include "syscall.h"

/* false: exit unsuccessfully. Like GNU false, all arguments are ignored
   except a sole --help/--version. */
int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--help") == 0)
    {
        puts("Usage: false [OPTION]...");
        puts("Exit unsuccessfully.");
        puts("");
        puts("      --help     display this help and exit");
        puts("      --version  output version information and exit");
        sys_exit(0);
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0)
    {
        puts("false (axiomeOS) 1.0");
        sys_exit(0);
    }
    sys_exit(1);
    return 1;
}
