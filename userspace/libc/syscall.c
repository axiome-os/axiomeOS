#include "syscall.h"
#include "errno.h"
#include "utime.h"
#include <stddef.h>

long ax_syscall6(long n, long a1, long a2, long a3, long a4, long a5, long a6)
{
    long ret;
    register long r0 __asm__("rax") = n;
    register long r1 __asm__("rdi") = a1;
    register long r2 __asm__("rsi") = a2;
    register long r3 __asm__("rdx") = a3;
    register long r4 __asm__("r10") = a4;
    register long r5 __asm__("r8")  = a5;
    register long r6 __asm__("r9")  = a6;
    __asm__ volatile ("syscall"
                      : "=a"(ret)
                      : "r"(r0), "r"(r1), "r"(r2), "r"(r3),
                        "r"(r4), "r"(r5), "r"(r6)
                      : "%rcx", "%r11", "memory");
    
    /* Handle negative errno values from kernel */
    if (ret < 0 && ret >= -4095)
    {
        errno = (int)(-ret);
        return -1;
    }
    return ret;
}

int open(const char *path, int flags)
{
    return (int)ax_syscall6(SYS_OPEN, (long)path, (long)flags, 0, 0, 0, 0);
}

int close(int fd)
{
    return (int)ax_syscall6(SYS_CLOSE, (long)fd, 0, 0, 0, 0, 0);
}

int set_thread_area(struct user_desc *u_info)
{
    return (int)ax_syscall6(SYS_SET_TLS, (long)u_info, 0, 0, 0, 0, 0);
}

int getrandom(void *buf, size_t len)
{
    return (int)ax_syscall6(SYS_GETRANDOM, (long)buf, (long)len,
                            0, 0, 0, 0);
}

long write(int fd, const void *buf, size_t len)
{
    return ax_syscall6(SYS_WRITE, (long)fd, (long)buf, (long)len, 0, 0, 0);
}

long read(int fd, void *buf, size_t len)
{
    return ax_syscall6(SYS_READ, (long)fd, (long)buf, (long)len, 0, 0, 0);
}

int mkdir(const char *path, unsigned int mode)
{
    (void)mode;
    return (int)ax_syscall6(SYS_MKDIR, (long)path, (long)mode, 0, 0, 0, 0);
}

int unlink(const char *path)
{
    return (int)ax_syscall6(SYS_UNLINK, (long)path, 0, 0, 0, 0, 0);
}

int rmdir(const char *path)
{
    return (int)ax_syscall6(SYS_RMDIR, (long)path, 0, 0, 0, 0, 0);
}

int readdir(const char *path, struct vfs_dirent *ents, int max)
{
    return (int)ax_syscall6(SYS_READDIR, (long)path, (long)ents, (long)max, 0, 0, 0);
}

int chdir(const char *path)
{
    return (int)ax_syscall6(SYS_CHDIR, (long)path, 0, 0, 0, 0, 0);
}

int getcwd(char *buf, size_t size)
{
    return (int)ax_syscall6(SYS_GETCWD, (long)buf, (long)size, 0, 0, 0, 0);
}

int fstat(int fd, struct stat *st)
{
    return (int)ax_syscall6(SYS_FSTAT, (long)fd, (long)st, 0, 0, 0, 0);
}

int stat(const char *path, struct stat *st)
{
    /* Use the path-based stat syscall so this works on directories too
       (open(path, O_RDONLY) would reject a directory with EISDIR). */
    return (int)ax_syscall6(SYS_STAT, (long)path, (long)st, 0, 0, 0, 0);
}

int dup2(int oldfd, int newfd)
{
    return (int)ax_syscall6(SYS_DUP2, (long)oldfd, (long)newfd, 0, 0, 0, 0);
}

int pipe(int fds[2])
{
    return (int)ax_syscall6(SYS_PIPE, (long)fds, 0, 0, 0, 0, 0);
}

int mount(int fstype, const char *mountpoint, int dev)
{
    return (int)ax_syscall6(SYS_MOUNT, (long)fstype, (long)mountpoint, (long)dev, 0, 0, 0);
}

int umount(const char *mountpoint)
{
    return (int)ax_syscall6(SYS_UMOUNT, (long)mountpoint, 0, 0, 0, 0, 0);
}

int mkfifo(const char *path)
{
    return (int)ax_syscall6(SYS_MKFIFO, (long)path, 0, 0, 0, 0, 0);
}

long driver_rescan(void)
{
    return ax_syscall6(SYS_DRIVER_RESCAN, 0, 0, 0, 0, 0, 0);
}

long sys_getpid(void) { return ax_syscall6(SYS_GETPID, 0, 0, 0, 0, 0, 0); }
long sys_yield(void) { return ax_syscall6(SYS_YIELD, 0, 0, 0, 0, 0, 0); }
long sys_fork(void)   { return ax_syscall6(SYS_FORK,   0, 0, 0, 0, 0, 0); }
long sys_spawn_cmd(const char *cmdline, size_t len)
{
    return ax_syscall6(SYS_SPAWN_CMD, (long)cmdline, (long)len, 0, 0, 0, 0);
}
int execve(const char *path, char *const argv[], char *const envp[])
{
    return (int)ax_syscall6(SYS_EXECVE, (long)path, (long)argv, (long)envp, 0, 0, 0);
}
long sys_waitpid(int pid, int *status)
{
    return ax_syscall6(SYS_WAITPID, (long)pid, (long)status, 0, 0, 0, 0);
}
long sys_setfg(int pid)
{
    return ax_syscall6(SYS_SETFG, (long)pid, 0, 0, 0, 0, 0);
}
long sys_waitpid_nb(int pid, int *status)
{
    return ax_syscall6(SYS_WAITPID_NB, (long)pid, (long)status, 0, 0, 0, 0);
}
int sys_ps(void *buf, int max)
{
    return (int)ax_syscall6(SYS_PS, (long)buf, (long)max, 0, 0, 0, 0);
}
/* Weak: host unit tests link syscall.c subsets without stdio.o. */
extern void ax_stdio_flush_all(void) __attribute__((weak));
void sys_exit(int code)
{
    /* Programs exit through here directly (bypassing libc exit()),
       so buffered stdout must be flushed now or it is lost. */
    if (ax_stdio_flush_all)
        ax_stdio_flush_all();
    ax_syscall6(SYS_EXIT, (long)code, 0, 0, 0, 0, 0);
}
void sys_reboot(void) { ax_syscall6(SYS_REBOOT, 0, 0, 0, 0, 0, 0); }
void sys_poweroff(void) { ax_syscall6(SYS_POWEROFF, 0, 0, 0, 0, 0, 0); }
int sys_getpwnam(const char *name, uid_t *uid, gid_t *gid)
{
    return (int)ax_syscall6(SYS_GETPWNAM, (long)name, (long)uid, (long)gid, 0, 0, 0);
}

int sys_reload_users(void)
{
    return (int)ax_syscall6(SYS_RELOAD_USERS, 0, 0, 0, 0, 0, 0);
}

int ipc_create(void)
{
    return (int)ax_syscall6(SYS_IPC_CREATE, 0, 0, 0, 0, 0, 0);
}

/* Synchronous (rendezvous) channel: the sender blocks until the
 * receiver consumes the message and donates its scheduling context. */
int ipc_create_sync(void)
{
    return (int)ax_syscall6(SYS_IPC_CREATE, 0x1 /* IPC_SYNC */, 0, 0, 0, 0, 0);
}
long ipc_send(int chan, const void *buf, size_t len)
{
    return ax_syscall6(SYS_IPC_SEND, (long)chan, (long)buf, (long)len, 0, 0, 0);
}
long ipc_recv(int chan, void *buf, size_t max)
{
    return ax_syscall6(SYS_IPC_RECV, (long)chan, (long)buf, (long)max, 0, 0, 0);
}

long shm_create(size_t bytes)
{
    return ax_syscall6(SYS_SHM_CREATE, (long)bytes, 0, 0, 0, 0, 0);
}
void *shm_attach(long id)
{
    long r = ax_syscall6(SYS_SHM_ATTACH, id, 0, 0, 0, 0, 0);
    /* Kernel errors come back as negative errno; surface them as NULL
       instead of a bogus near--1 pointer callers dereference. */
    if (r < 0)
        return 0;
    return (void *)r;
}

void shm_destroy(long id)
{
    ax_syscall6(SYS_SHM_DESTROY, id, 0, 0, 0, 0, 0);
}

int fcntl(int fd, int cmd, int arg)
{
    return (int)ax_syscall6(SYS_FCNTL, fd, cmd, arg, 0, 0, 0);
}

long ioctl(int fd, unsigned long request, void *arg)
{
    return ax_syscall6(SYS_IOCTL, (long)fd, (long)request, (long)arg, 0, 0, 0);
}

int sock_create(int domain, int type, int proto)
{
    return (int)ax_syscall6(SYS_SOCKET_CREATE, (long)domain, (long)type,
                        (long)proto, 0, 0, 0);
}

int sock_bind(int fd, const struct sockaddr *addr, int addrlen)
{
    return (int)ax_syscall6(SYS_SOCKET_BIND, (long)fd, (long)addr,
                        (long)addrlen, 0, 0, 0);
}

int sock_connect(int fd, const struct sockaddr *addr, int addrlen)
{
    return (int)ax_syscall6(SYS_SOCKET_CONNECT, (long)fd, (long)addr,
                        (long)addrlen, 0, 0, 0);
}

int sock_listen(int fd)
{
    return (int)ax_syscall6(SYS_SOCKET_LISTEN, (long)fd, 0, 0, 0, 0, 0);
}

int sock_accept(int fd)
{
    return (int)ax_syscall6(SYS_SOCKET_ACCEPT, (long)fd, 0, 0, 0, 0, 0);
}

long sock_send(int fd, const void *buf, size_t len)
{
    return ax_syscall6(SYS_SOCKET_SEND, (long)fd, (long)buf, (long)len, 0, 0, 0);
}

long sock_recv(int fd, void *buf, size_t max)
{
    return ax_syscall6(SYS_SOCKET_RECV, (long)fd, (long)buf, (long)max, 0, 0, 0);
}

long sock_sendto(int fd, const void *buf, size_t len,
                 const struct sockaddr *addr, int addrlen)
{
    return ax_syscall6(SYS_SOCKET_SENDTO, (long)fd, (long)buf, (long)len,
                       (long)addr, (long)addrlen, 0);
}

long sock_recvfrom(int fd, void *buf, size_t max,
                   struct sockaddr *addr, int *addrlen)
{
    return ax_syscall6(SYS_SOCKET_RECVFROM, (long)fd, (long)buf, (long)max,
                       (long)addr, (long)addrlen, 0);
}

int sock_shutdown(int fd, int how)
{
    return (int)ax_syscall6(SYS_SOCKET_SHUTDOWN, (long)fd, (long)how, 0, 0, 0, 0);
}

int sock_getsockname(int fd, struct sockaddr *addr, int *addrlen)
{
    return (int)ax_syscall6(SYS_SOCKET_GETSOCKNAME, (long)fd, (long)addr,
                            (long)addrlen, 0, 0, 0);
}

int sock_close(int fd)
{
    return (int)ax_syscall6(SYS_SOCKET_CLOSE, (long)fd, 0, 0, 0, 0, 0);
}

int dns_resolve(const char *name, uint32_t *ip_out)
{
    return (int)ax_syscall6(SYS_DNS_RESOLVE, (long)name, (long)ip_out, 0, 0, 0, 0);
}

int ntp_sync(uint32_t server, unsigned short port, unsigned int timeout_ms,
             long long *offset_us)
{
    return (int)ax_syscall6(SYS_NTP_SYNC, (long)server, (long)port,
                            (long)timeout_ms, (long)offset_us, 0, 0);
}

int ping(uint32_t dst_be32, uint32_t timeout_ms, uint32_t *rtt_us)
{
    return (int)ax_syscall6(SYS_PING, (long)dst_be32, (long)timeout_ms,
                        (long)rtt_us, 0, 0, 0);
}

int arp_resolve_if(const char *ifname, uint32_t ip, uint8_t mac[6])
{
    return (int)ax_syscall6(SYS_ARP_RESOLVE, (long)ifname, (long)ip,
                            (long)mac, 0, 0, 0);
}

int icmp_probe(uint32_t dst, unsigned ttl, unsigned timeout_ms,
               uint32_t *src_out, uint32_t *rtt_us)
{
    return (int)ax_syscall6(SYS_ICMP_PROBE, (long)dst, (long)ttl,
                            (long)timeout_ms, (long)src_out, (long)rtt_us, 0);
}

uid_t getuid(void)  { return (uid_t)ax_syscall6(SYS_GETUID, 0,0,0,0,0,0); }
uid_t geteuid(void) { return (uid_t)ax_syscall6(SYS_GETEUID, 0,0,0,0,0,0); }
gid_t getgid(void)  { return (gid_t)ax_syscall6(SYS_GETGID, 0,0,0,0,0,0); }
gid_t getegid(void) { return (gid_t)ax_syscall6(SYS_GETEGID, 0,0,0,0,0,0); }
int  getrole(void)  { return (int)ax_syscall6(SYS_GETROLE, 0,0,0,0,0,0); }
unsigned long long getcap(void) { return (unsigned long long)ax_syscall6(SYS_GETCAP, 0,0,0,0,0,0); }
int  setuid(uid_t uid) { return (int)ax_syscall6(SYS_SETUID, (long)uid, 0,0,0,0,0); }
int  setgid(gid_t gid) { return (int)ax_syscall6(SYS_SETGID, (long)gid, 0,0,0,0,0); }
int  chmod(const char *path, unsigned int mode)
{
    return (int)ax_syscall6(SYS_CHMOD, (long)path, (long)mode, 0,0,0,0);
}
int  chown(const char *path, uid_t uid, gid_t gid)
{
    return (int)ax_syscall6(SYS_CHOWN, (long)path, (long)uid, (long)gid, 0,0,0);
}
int  sys_authenticate(const char *user, const char *pass)
{
    return (int)ax_syscall6(SYS_AUTHENTICATE, (long)user, (long)pass, 0,0,0,0);
}

long fb_mmap(int fd, uint64_t off, void *virt, size_t len)
{
    return ax_syscall6(SYS_MMAP, (long)fd, (long)off, (long)virt, (long)len, 0, 0);
}

void *mmap(int fd, uint64_t off, uint64_t virt, size_t len,
           uint64_t flags, uint64_t prot)
{
    return (void *)ax_syscall6(SYS_MMAP, (long)fd, (long)off, (long)virt,
                               (long)len, (long)flags, (long)prot);
}

int munmap(uint64_t addr, size_t len)
{
    return (int)ax_syscall6(SYS_MUNMAP, (long)addr, (long)len,
                            0, 0, 0, 0);
}

void *brk(void *addr)
{
    return (void *)ax_syscall6(SYS_BRK, (long)addr, 0, 0, 0, 0, 0);
}

int sys_watchdog_register(unsigned long period_ms)
{
    return (int)ax_syscall6(SYS_WATCHDOG_REGISTER, (long)period_ms, 0, 0, 0,
                            0, 0);
}

int sys_watchdog_ping(void)
{
    return (int)ax_syscall6(SYS_WATCHDOG_PING, 0, 0, 0, 0, 0, 0);
}

int sys_setquota(unsigned long quota_us, unsigned long period_us)
{
    return (int)ax_syscall6(SYS_SETQUOTA, (long)quota_us, (long)period_us, 0,
                            0, 0, 0);
}

int sys_setmemlimit(unsigned long limit_kib)
{
    return (int)ax_syscall6(SYS_SETMEMLIMIT, (long)limit_kib, 0, 0, 0, 0, 0);
}

int sys_setqos(int qos)
{
    return (int)ax_syscall6(SYS_SETQOS, (long)qos, 0, 0, 0, 0, 0);
}

int sys_futex(int op, volatile int *uaddr)
{
    return (int)ax_syscall6(SYS_FUTEX, (long)op, (long)uaddr, 0, 0, 0, 0);
}

int sys_setqos_max(int pid, int qos)
{
    return (int)ax_syscall6(SYS_SETQOS_MAX, (long)pid, (long)qos, 0, 0, 0, 0);
}

int sys_set_deadline(unsigned long runtime_us, unsigned long deadline_us,
                     unsigned long period_us)
{
    return (int)ax_syscall6(SYS_SET_DEADLINE, (long)runtime_us,
                            (long)deadline_us, (long)period_us, 0, 0, 0);
}

int sys_set_foreground(int pid)
{
    return (int)ax_syscall6(SYS_SET_FOREGROUND, (long)pid, 0, 0, 0, 0, 0);
}

/* ---- loadable kernel modules (.kxt) ---- */
long kxtload(const char *path)
{
    return ax_syscall6(SYS_MODULE_LOAD, (long)path, 0, 0, 0, 0, 0);
}
long kxtunload(const char *name)
{
    return ax_syscall6(SYS_MODULE_UNLOAD, (long)name, 0, 0, 0, 0, 0);
}

int uname(struct utsname *buf)
{
    return (int)ax_syscall6(SYS_UNAME, (long)buf, 0, 0, 0, 0, 0);
}

long lseek(int fd, long offset, int whence)
{
    return ax_syscall6(SYS_LSEEK, (long)fd, offset, (long)whence, 0, 0, 0);
}

long pread(int fd, void *buf, size_t len, long off)
{
    return ax_syscall6(SYS_PREAD, (long)fd, (long)buf, (long)len, off, 0, 0);
}

long pwrite(int fd, const void *buf, size_t len, long off)
{
    return ax_syscall6(SYS_PWRITE, (long)fd, (long)buf, (long)len, off, 0, 0);
}

/* ---- Batch-0 wrappers ---- */

int lstat(const char *path, struct stat *st)
{
    return (int)ax_syscall6(SYS_LSTAT, (long)path, (long)st, 0, 0, 0, 0);
}

int statfs(const char *path, struct statfs *buf)
{
    return (int)ax_syscall6(SYS_STATFS, (long)path, (long)buf, 0, 0, 0, 0);
}

int dup(int oldfd)
{
    return (int)ax_syscall6(SYS_DUP, (long)oldfd, 0, 0, 0, 0, 0);
}

int rename(const char *oldpath, const char *newpath)
{
    return (int)ax_syscall6(SYS_RENAME, (long)oldpath, (long)newpath, 0, 0, 0, 0);
}

int link(const char *oldpath, const char *newpath)
{
    return (int)ax_syscall6(SYS_LINK, (long)oldpath, (long)newpath, 0, 0, 0, 0);
}

int symlink(const char *target, const char *linkpath)
{
    return (int)ax_syscall6(SYS_SYMLINK, (long)target, (long)linkpath, 0, 0, 0, 0);
}

long readlink(const char *path, char *buf, size_t bufsz)
{
    return ax_syscall6(SYS_READLINK, (long)path, (long)buf, (long)bufsz, 0, 0, 0);
}

int access(const char *path, int mode)
{
    return (int)ax_syscall6(SYS_ACCESS, (long)path, (long)mode, 0, 0, 0, 0);
}

int sys_utime(const char *path, long long atime, long long mtime)
{
    return (int)ax_syscall6(SYS_UTIME, (long)path, (long)atime, (long)mtime, 0, 0, 0);
}

long getpid(void)
{
    return ax_syscall6(SYS_GETPID, 0, 0, 0, 0, 0, 0);
}

int utime(const char *path, const struct utimbuf *times)
{
    long long a = -1, m = -1;   /* -1 = now (sys_utime convention) */
    if (times)
    {
        a = (long long)times->actime;
        m = (long long)times->modtime;
    }
    return sys_utime(path, a, m);
}

int truncate(const char *path, unsigned long long length)
{
    return (int)ax_syscall6(SYS_TRUNCATE, (long)path, (long)length, 0, 0, 0, 0);
}

long sys_uptime(void)
{
    return ax_syscall6(SYS_UPTIME, 0, 0, 0, 0, 0, 0);
}

int sys_getpwuid(unsigned int uid, char *namebuf, size_t bufsz)
{
    return (int)ax_syscall6(SYS_GETPWUID, (long)uid, (long)namebuf,
                            (long)bufsz, 0, 0, 0);
}

int sys_meminfo(struct meminfo *mi)
{
    return (int)ax_syscall6(SYS_MEMINFO, (long)mi, 0, 0, 0, 0, 0);
}

long sys_spawnve(const char *path, char *const argv[], char *const envp[])
{
    return ax_syscall6(SYS_SPAWNVE, (long)path, (long)argv, (long)envp, 0, 0, 0);
}

int sys_shm_stat(int id, uint64_t *pages, int *owner_pid)
{
    return ax_syscall6(SYS_SHM_STAT, (long)id, (long)pages,
                       (long)owner_pid, 0, 0, 0);
}

int sys_shm_detach(int id)
{
    return ax_syscall6(SYS_SHM_DETACH, (long)id, 0, 0, 0, 0, 0);
}

int sys_sethostname(const char *name)
{
    return (int)ax_syscall6(SYS_SETHOSTNAME, (long)name, 0, 0, 0, 0, 0);
}

int sys_mountlist(struct mount_info *out, int max)
{
    return (int)ax_syscall6(SYS_MOUNTLIST, (long)out, (long)max, 0, 0, 0, 0);
}

int sys_settime(unsigned long long utc_sec)
{
    return (int)ax_syscall6(SYS_SETTIME, (long)utc_sec, 0, 0, 0, 0, 0);
}

#define AX_TCGETS 0x5401
int isatty(int fd)
{
    return ioctl(fd, AX_TCGETS, 0) == 0;
}

int poll(struct pollfd *fds, unsigned long nfds, int timeout_ms)
{
    return (int)ax_syscall6(SYS_POLL, (long)fds, (long)nfds,
                            (long)timeout_ms, 0, 0, 0);
}
