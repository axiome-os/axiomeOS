#include "syscall.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"

/* su: switch user / elevate to the administrator (root, uid 0) principal.
 *
 * `su` is installed setuid-root (owner uid 0, mode 4755), so the kernel's
 * exec path (S_ISUID) launches it with euid 0 and the ROLE_ADMIN capability
 * set.  From there it can assume the target identity and spawn a shell as
 * that principal.  Without the setuid bit, a regular user lacks CAP_SETUID
 * and su fails gracefully ("setuid failed").
 *
 * Policy:
 *   * already the target identity (ruid==euid==tuid): spawn a shell directly.
 *   * genuine root (ruid==0): may su to any user, password-less.
 *   * regular user: may only `su` to root/admin (tuid==0), after proving the
 *     caller's own password.  `su <other user>` is denied for non-root.
 */
static int read_line(char *buf, int max)
{
    int i = 0;
    for (;;)
    {
        int c = getchar();
        if (c < 0) { ax_syscall6(SYS_YIELD, 0, 0, 0, 0, 0, 0); continue; }
        if (c == '\n' || c == '\r') break;
        if (i < max - 1) buf[i++] = (char)c;
    }
    buf[i] = 0;
    return i;
}

static int spawn_shell(void)
{
    /* Re-exec a shell as the current (target) identity. */
    long pid = sys_spawn_cmd("sh", 2);
    if (pid < 0)
    {
        printf("su: failed to start shell\n");
        return 1;
    }
    int status = 0;
    sys_waitpid((int)pid, &status);
    return 0;
}

int main(int argc, char **argv)
{
    const char *target_name = (argc > 1) ? argv[1] : "root";
    uid_t tuid = 0;
    gid_t tgid = 0;

    /* Resolve the target user by name, then fall back to a numeric uid. */
    if (sys_getpwnam(target_name, &tuid, &tgid) != 0)
    {
        tuid = (uid_t)atoi(target_name);
        tgid = tuid;
    }

    uid_t ruid = getuid();
    uid_t euid = geteuid();

    int authorized = 0;

    if (ruid == tuid && euid == tuid)
    {
        /* Already running as the target identity: nothing to change. */
        authorized = 1;
    }
    else if (ruid == 0)
    {
        /* Genuine root may switch to any user, password-less. */
        authorized = 1;
    }
    else if (tuid == 0)
    {
        /* Regular user elevating to administrator: prove you are who you
         * claim to be (your own password authorizes elevation). */
        char name[64];
        char pass[128];
        if (sys_getpwuid(ruid, name, sizeof(name)) == 0 && name[0])
        {
            printf("su: password for %s: ", name);
            read_line(pass, sizeof(pass));
            putchar('\n');
            if (sys_authenticate(name, pass) == (int)ruid)
                authorized = 1;
        }
    }

    if (!authorized)
    {
        printf("su: authentication failed\n");
        return 1;
    }

    if (setuid(tuid) < 0)
    {
        printf("su: setuid to uid %u failed (need CAP_SETUID)\n",
               (unsigned int)tuid);
        return 1;
    }
    if (setgid(tgid) < 0)
    {
        printf("su: setgid to gid %u failed\n", (unsigned int)tgid);
        return 1;
    }

    return spawn_shell();
}
