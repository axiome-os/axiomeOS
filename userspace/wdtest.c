#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "time.h"
#include "syscall.h"

/* Heartbeat-watchdog test (PR9):
 *   wdtest ok    register 1000 ms, ping every 250 ms for 4 s, exit 0
 *   wdtest stall register 1000 ms, ping 1 s, then stop pinging and sleep:
 *                the kernel watchdog should SIGKILL us (exit 137)
 */
int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: wdtest <ok|stall>\n");
        return 2;
    }
    if (sys_watchdog_register(1000) != 0) {
        printf("wdtest: register failed\n");
        return 3;
    }
    printf("wdtest: registered 1000ms period, mode=%s\n", argv[1]);
    fflush(stdout);
    for (int i = 0; i < 4; i++) {
        struct timespec ts;
        ts.tv_sec = 0;
        ts.tv_nsec = 250000000L;
        nanosleep(&ts, 0);
        sys_watchdog_ping();
    }
    if (strcmp(argv[1], "stall") == 0) {
        printf("wdtest: stopping pings (expect SIGKILL)\n");
        fflush(stdout);
        for (;;) {
            struct timespec ts;
            ts.tv_sec = 5;
            ts.tv_nsec = 0;
            nanosleep(&ts, 0);
        }
    }
    printf("wdtest: pinged ok for 1s\n");
    sys_watchdog_register(0);
    return 0;
}
