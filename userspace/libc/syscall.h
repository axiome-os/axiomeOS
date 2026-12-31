#ifndef AXIOME_LIBC_SYSCALL_H
#define AXIOME_LIBC_SYSCALL_H

#include <stddef.h>
#include <stdint.h>
#include "sys/types.h"

long ax_syscall6(long n, long a1, long a2, long a3, long a4, long a5, long a6);

/*
 * Syscall numbers come from the single source of truth shared with the kernel
 * (issue #33).  Never redefine them here.
 */
#include "syscall_numbers.h"

/* Open flags (subset of POSIX, must match kernel/vfs.h). */
#define O_RDONLY  0x0000
#define O_WRONLY  0x0001
#define O_RDWR    0x0002
#define O_CREAT   0x0100
#define O_TRUNC   0x0200
#define O_APPEND  0x0400
#define O_CLOEXEC 0x40000

#define DT_FILE   0
#define DT_DIR    1
#define DT_LNK    2

#define S_IFREG 0x8000
#define S_IFDIR 0x4000
#define S_IFLNK 0xA000
#define S_ISLNK(m) (((m) & 0xF000) == S_IFLNK)
#define S_ISDIR(m) (((m) & 0xF000) == S_IFDIR)
#define S_ISREG(m) (((m) & 0xF000) == S_IFREG)
#define S_IFIFO 0x1000
#define S_ISFIFO(m) (((m) & 0xF000) == S_IFIFO)

#define FS_RAMFS 0
#define FS_FAT32 1
#define FS_AXIOMEFS 2

struct vfs_dirent {
    unsigned char type;
    char name[256];
};

/* Layout must match kernel/syscall.h struct stat exactly (Batch 0 ABI). */
struct stat {
    unsigned long long st_dev;
    unsigned long long st_ino;
    unsigned int st_mode;
    unsigned int st_nlink;
    unsigned int st_uid;
    unsigned int st_gid;
    unsigned long long st_size;
    long long st_atime;
    long long st_mtime;
    long long st_ctime;
};

/* Layout must match kernel/syscall.h struct statfs exactly. */
struct statfs {
    unsigned long long f_bsize;
    unsigned long long f_blocks;
    unsigned long long f_bfree;
    unsigned long long f_bavail;
    unsigned long long f_files;
    unsigned long long f_ffree;
    unsigned int f_fsid;
    char f_fstypename[16];
};

/* Layout must match kernel/syscall.h struct meminfo exactly. */
struct meminfo {
    unsigned long long total_bytes;
    unsigned long long free_bytes;
};

/* Layout must match kernel/vfs.h struct mount_info exactly. */
struct mount_info {
    char mountpoint[64];
    int fs_type;
};

/* struct user_desc, as used by set_thread_area (from <asm/ldt.h>).
   Layout must match kernel/tls.h. */
struct user_desc {
    unsigned int entry_number;
    unsigned int base_addr;
    unsigned int limit;
    unsigned int seg_32bit:1;
    unsigned int contents:2;
    unsigned int read_exec_only:1;
    unsigned int limit_in_pages:1;
    unsigned int seg_not_present:1;
    unsigned int useable:1;
    unsigned int lm:1;
};

int set_thread_area(struct user_desc *u_info);

int getrandom(void *buf, size_t len);

int open(const char *path, int flags);
int close(int fd);
long write(int fd, const void *buf, size_t len);
long read(int fd, void *buf, size_t len);
int mkdir(const char *path, unsigned int mode);
int unlink(const char *path);
int rmdir(const char *path);
int readdir(const char *path, struct vfs_dirent *ents, int max);
int chdir(const char *path);
int getcwd(char *buf, size_t size);
int fstat(int fd, struct stat *st);
int stat(const char *path, struct stat *st);
int lstat(const char *path, struct stat *st);
int statfs(const char *path, struct statfs *buf);
int dup2(int oldfd, int newfd);
int dup(int oldfd);
int rename(const char *oldpath, const char *newpath);
int link(const char *oldpath, const char *newpath);
int symlink(const char *target, const char *linkpath);
long readlink(const char *path, char *buf, size_t bufsz);
#define F_OK 0
#define R_OK 4
#define W_OK 2
#define X_OK 1
int access(const char *path, int mode);
/* atime/mtime: >= 0 sets that time, -1 = now, -2 = leave unchanged.
   (POSIX utime(path, struct utimbuf *) lives in <utime.h>.) */
int sys_utime(const char *path, long long atime, long long mtime);
int truncate(const char *path, unsigned long long length);
long sys_uptime(void);
int sys_getpwuid(unsigned int uid, char *namebuf, size_t bufsz);
int sys_meminfo(struct meminfo *mi);
/* Spawn a child with a real argv/envp (PATH-search when path has no '/'
   behaviour is: if path contains '/', exec it directly, else search
   /, /bin, /Binaries like sys_spawn_cmd). Returns child pid or -1. */
long sys_spawnve(const char *path, char *const argv[], char *const envp[]);
int sys_shm_stat(int id, uint64_t *pages, int *owner_pid);
int sys_shm_detach(int id);
int sys_sethostname(const char *name);
int sys_mountlist(struct mount_info *out, int max);
int sys_settime(unsigned long long utc_sec);
int pipe(int fds[2]);
int mount(int fstype, const char *mountpoint, int dev);
int umount(const char *mountpoint);
int mkfifo(const char *path);
long driver_rescan(void);

long sys_getpid(void);
long sys_fork(void);
long sys_spawn_cmd(const char *cmdline, size_t len);
int execve(const char *path, char *const argv[], char *const envp[]);
long sys_waitpid(int pid, int *status);
long sys_waitpid_nb(int pid, int *status);
long sys_setfg(int pid); /* tty Ctrl-C foreground routing (0 = clear) */
int sys_ps(void *buf, int max);
void sys_exit(int code) __attribute__((noreturn));
long sys_yield(void);

/* ---- system power control (reboot / power-off) ---- */
void sys_reboot(void);
void sys_poweroff(void);

int ipc_create(void);
int ipc_create_sync(void);
long ipc_send(int chan, const void *buf, size_t len);
long ipc_recv(int chan, void *buf, size_t max);

long shm_create(size_t bytes);
void *shm_attach(long id);
void shm_destroy(long id);
int fcntl(int fd, int cmd, int arg);
long ioctl(int fd, unsigned long request, void *arg);

struct pollfd;
int poll(struct pollfd *fds, unsigned long nfds, int timeout_ms);

#define AF_INET  2
#define SOCK_DGRAM  2
#define SOCK_STREAM 1

struct sockaddr {
    unsigned short sa_family;
    char           sa_data[14];
};

struct sockaddr_in {
    unsigned short sin_family;
    unsigned short sin_port;
    unsigned int   sin_addr;
    char           sin_zero[8];
};

int sock_create(int domain, int type, int proto);
int sock_bind(int fd, const struct sockaddr *addr, int addrlen);
int sock_connect(int fd, const struct sockaddr *addr, int addrlen);
int sock_listen(int fd);
int sock_accept(int fd);
long sock_send(int fd, const void *buf, size_t len);
long sock_recv(int fd, void *buf, size_t max);
long sock_sendto(int fd, const void *buf, size_t len,
                 const struct sockaddr *addr, int addrlen);
long sock_recvfrom(int fd, void *buf, size_t max,
                   struct sockaddr *addr, int *addrlen);
int sock_shutdown(int fd, int how);
int sock_getsockname(int fd, struct sockaddr *addr, int *addrlen);
int sock_close(int fd);

#define SHUT_RD   0
#define SHUT_WR   1
#define SHUT_RDWR 2

/* ---- DNS / ICMP (Phase 13) ---- */
int dns_resolve(const char *name, uint32_t *ip_out);
int ping(uint32_t dst_be32, uint32_t timeout_ms, uint32_t *rtt_us);

/* Query an NTP server; offset_us = server time - local time. */
int ntp_sync(uint32_t server, unsigned short port, unsigned int timeout_ms,
             long long *offset_us);

/* Resolve IPv4 address `ip` to a MAC address on interface `ifname` via the
   kernel's ARP client.  Fills `mac` (6 bytes).  Returns 0 on success, -1 on
   timeout or unknown interface. */
int arp_resolve_if(const char *ifname, uint32_t ip, uint8_t mac[6]);

/*
 * ICMP probe with forced IP TTL (traceroute building block).
 * Returns: 0 = echo reply from dst (destination reached, *rtt_us set),
 *          1 = ICMP Time Exceeded from *src_out (intermediate hop),
 *         -1 = timeout or error.
 */
int icmp_probe(uint32_t dst, unsigned ttl, unsigned timeout_ms,
               uint32_t *src_out, uint32_t *rtt_us);

/* Must match kernel/sched.h struct proc_info exactly */
struct proc_info {
    int pid;
    int parent_pid;
    int state;
    int uid;
    char name[16];
};

#define PROC_READY    0
#define PROC_RUNNING  1
#define PROC_BLOCKED  2
#define PROC_ZOMBIE   3

typedef unsigned int uid_t;
typedef unsigned int gid_t;

enum user_role {
    ROLE_GUEST  = 0,
    ROLE_USER   = 1,
    ROLE_ADMIN  = 2,
    ROLE_SYSTEM = 3
};

#define S_ISUID  04000
#define S_ISGID  02000
#define S_IRUSR  00400
#define S_IWUSR  00200
#define S_IXUSR  00100
#define S_IRGRP  00040
#define S_IWGRP  00020
#define S_IXGRP  00010
#define S_IROTH  00004
#define S_IWOTH  00002
#define S_IXOTH  00001

uid_t getuid(void);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
int getrole(void);
unsigned long long getcap(void);

int setuid(uid_t uid);
int setgid(gid_t gid);
int sys_getpwnam(const char *name, uid_t *uid, gid_t *gid);
int sys_reload_users(void);
int chmod(const char *path, unsigned int mode);
int chown(const char *path, uid_t uid, gid_t gid);

/* read /etc/passwd, verify credentials, return uid or -1 */
int sys_authenticate(const char *user, const char *pass);

/* ---- framebuffer mmap ---- */
long fb_mmap(int fd, uint64_t off, void *virt, size_t len);

/* mmap with the custom ABI (fd, off, virt, len, flags, prot).
   fd = -1 selects an anonymous mapping; virt is the target address. */
void *mmap(int fd, uint64_t off, uint64_t virt, size_t len,
           uint64_t flags, uint64_t prot);
int munmap(uint64_t addr, size_t len);
void *brk(void *addr);

/* Heartbeat watchdog (SYS_WATCHDOG_REGISTER 100 / SYS_WATCHDOG_PING 101):
   arm a period in ms (0 disarms), then ping at least that often or the
   kernel SIGKILLs this thread. */
int sys_watchdog_register(unsigned long period_ms);
int sys_watchdog_ping(void);

/* Resource quotas (SYS_SETQUOTA/SYS_SETMEMLIMIT): calling thread only,
   0 = unlimited. CPU quota: quota_us of CPU per period_us window. */
int sys_setquota(unsigned long quota_us, unsigned long period_us);
int sys_setmemlimit(unsigned long limit_kib);

/* Hybrid scheduler (synthesis_scheduler.md): QoS classes for the
 * calling thread (values must match kernel enum qos), a deadline
 * reservation in microseconds (privileged; runtime 0 clears), and
 * the window-server foreground hint (privileged). */
#define AX_QOS_INTERACTIVE 0
#define AX_QOS_DEFAULT     1
#define AX_QOS_UTILITY     2
#define AX_QOS_BACKGROUND  3
int sys_setqos(int qos);
/* Owner-aware lock over a shared 4-byte word (pid owner, 0 = free).
 * The fast path is userspace CAS; these block/donate in the kernel. */
#define FUTEX_LOCK   0
#define FUTEX_UNLOCK 1
int sys_futex(int op, volatile int *uaddr);
int sys_setqos_max(int pid, int qos);
int sys_set_deadline(unsigned long runtime_us, unsigned long deadline_us,
                     unsigned long period_us);
int sys_set_foreground(int pid);

/* ---- loadable kernel modules (.kxt) ---- */
long kxtload(const char *path);
long kxtunload(const char *name);

/* ---- system info ---- */
#define UTSNAME_LEN 65
struct utsname {
    char sysname[UTSNAME_LEN];
    char nodename[UTSNAME_LEN];
    char release[UTSNAME_LEN];
    char version[UTSNAME_LEN];
    char machine[UTSNAME_LEN];
    char domainname[UTSNAME_LEN];
};
int uname(struct utsname *buf);

/* ---- file positioning / positional I/O (issue #28) ---- */
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

long lseek(int fd, long offset, int whence);
long pread(int fd, void *buf, size_t len, long off);
long pwrite(int fd, const void *buf, size_t len, long off);

#endif
