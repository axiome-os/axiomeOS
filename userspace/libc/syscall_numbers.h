#ifndef AXIOME_SYSCALL_NUMBERS_H
#define AXIOME_SYSCALL_NUMBERS_H

/*
 * Single source of truth for syscall numbers.
 *
 * Both the kernel (kernel/syscall.h via the table in syscall.c) and the
 * userspace libc (userspace/libc/syscall.h) must agree on these
 * numbers.  They were previously copy-pasted into two headers with no build
 * time check, so a mismatch silently corrupted the ABI.  Now both headers
 * include THIS file, and a pointer-size static assertion in syscall.c links
 * the dispatch table to the numbers so any drift fails the build.
 *
 * Keep this number-stable: appending is fine, reordering/renumbering breaks
 * every already-built userspace program.
 */

#define SYS_PRINT   0
#define SYS_YIELD   1
#define SYS_EXIT    2
#define SYS_FORK    3

#define SYS_GETPID  5
#define SYS_WAITPID 6
#define SYS_WRITE   7
#define SYS_READ    8
#define SYS_SPAWN_CMD 9
#define SYS_PS     10
#define SYS_OPEN   11
#define SYS_CLOSE  12
#define SYS_MKDIR  13
#define SYS_UNLINK 14
#define SYS_READDIR 15
#define SYS_CHDIR  16
#define SYS_GETCWD 17
#define SYS_FSTAT  18
#define SYS_DUP2   19
#define SYS_PIPE   20
#define SYS_MOUNT  21
#define SYS_UMOUNT 22
#define SYS_KILL   23
#define SYS_SIGACTION 24
#define SYS_SIGRETURN 25
#define SYS_IPC_CREATE 26
#define SYS_IPC_SEND 27
#define SYS_IPC_RECV 28
#define SYS_SHM_CREATE 29
#define SYS_SHM_ATTACH 30
#define SYS_MKFIFO 31
#define SYS_DRIVER_RESCAN 32
#define SYS_SOCKET_CREATE 33
#define SYS_SOCKET_BIND   34
#define SYS_SOCKET_CONNECT 35
#define SYS_SOCKET_SEND   36
#define SYS_SOCKET_RECV   37
#define SYS_SOCKET_CLOSE  38
#define SYS_SOCKET_LISTEN 39
#define SYS_SOCKET_ACCEPT 40

/* ---- user rank system ---- */
#define SYS_GETUID   41
#define SYS_GETEUID  42
#define SYS_GETGID   43
#define SYS_GETEGID  44
#define SYS_SETUID   45
#define SYS_SETGID   46
#define SYS_GETROLE  47
#define SYS_CHMOD    48
#define SYS_CHOWN    49
#define SYS_GETCAP   50
#define SYS_SETCAP   51
#define SYS_GETPWNAM 52

/* ---- loadable kernel modules (.kxt) ---- */
#define SYS_MODULE_LOAD   53
#define SYS_MODULE_UNLOAD 54
#define SYS_MMAP          55

/* ---- system info ---- */
#define SYS_UNAME         56
#define SYS_RELOAD_USERS  57
#define SYS_EXECVE        58

/* ---- time ---- */
#define SYS_TIME          59
#define SYS_GETTIMEOFDAY  60
#define SYS_NANOSLEEP     61

/* ---- file positioning / positional I/O (issue #28) ---- */
#define SYS_LSEEK         62
#define SYS_PREAD         63
#define SYS_PWRITE        64

/* ---- path-based stat (issue #28: stat() crashed on directories) ---- */
#define SYS_STAT          65

/* ---- remove an (empty) directory (issue #31: rm -r) ---- */
#define SYS_RMDIR         66

/* ---- verify a username/password pair via the kernel (issue #32) ---- */
#define SYS_AUTHENTICATE  67

/* ---- networking services (Phase 13) ---- */
#define SYS_DNS_RESOLVE   68   /* dns_resolve(name, ip_out) */
#define SYS_PING          69   /* ping(dst_be32, timeout_ms, *rtt_us) */

/* ---- non-blocking child reap for compositors (axwm polls this per frame)
   instead of stalling on a blocking waitpid) ---- */
#define SYS_WAITPID_NB    70   /* waitpid_nb(pid, *status): pid, -ECHILD, -EAGAIN */

/* ---- system power control (reboot / ACPI S5 power-off) ---- */
#define SYS_REBOOT        71   /* sys_reboot(): 8042 reset pulse           */
#define SYS_POWEROFF      72   /* sys_poweroff(): ACPI S5 via PM1a_CNT     */

#define SYS_GFX_FLIP      73   /* sys_gfx_flip(resource_id): page-flip scanout */

#define SYS_SHM_DESTROY   74   /* sys_shm_destroy(id): free a shared memory segment */

#define SYS_FCNTL         75   /* sys_fcntl(fd, cmd, arg): file descriptor control */
#define SYS_IOCTL         76   /* sys_ioctl(fd, request, arg): device control */

#define SYS_GFX_SUBMIT_3D 77 /* sys_gfx_submit_3d(ctx_id, cmd_buf, cmd_size) */

/* ---- memory management ---- */
#define SYS_MUNMAP       78   /* munmap(addr, len)                     */
#define SYS_BRK         79    /* brk(new_end)                          */

/* ---- system services ---- */
#define SYS_GETRANDOM   80   /* getrandom(buf, len)                  */
#define SYS_SET_TLS     81   /* set_thread_area(...)                */
#define SYS_SETFG       82   /* sys_setfg(pid): tty foreground pid for Ctrl-C */

/* ---- unix utilities batch (Batch 0: fs metadata + spawnve) ---- */
#define SYS_RENAME      83   /* rename(oldpath, newpath) */
#define SYS_LINK        84   /* link(oldpath, newpath) */
#define SYS_SYMLINK     85   /* symlink(target, linkpath) */
#define SYS_READLINK    86   /* readlink(path, buf, bufsz) -> bytes copied */
#define SYS_ACCESS      87   /* access(path, mode): F_OK/R_OK/W_OK/X_OK */
#define SYS_UTIME       88   /* utime(path, atime, mtime); -2=keep, -1=now */
#define SYS_TRUNCATE    89   /* truncate(path, length) */
#define SYS_STATFS      90   /* statfs(path, struct statfs *) */
#define SYS_DUP         91   /* dup(oldfd) -> lowest free fd */
#define SYS_LSTAT       92   /* lstat(path, struct stat *): no final follow */
#define SYS_SPAWNVE     93   /* spawnve(path, argv[], envp[]) -> pid (0=search) */
#define SYS_UPTIME      94   /* uptime() -> monotonic seconds since boot */
#define SYS_GETPWUID    95   /* getpwuid(uid, namebuf, bufsz) -> name len/-1 */
#define SYS_MEMINFO     96   /* meminfo(struct meminfo *): PMM totals */
#define SYS_SETHOSTNAME 97   /* sethostname(name): admin only */
#define SYS_MOUNTLIST   98   /* mountlist(struct mount_info *, max) -> count */
#define SYS_SETTIME     99   /* settime(utc_seconds): admin only */

/* ---- heartbeat watchdog (sd_notify-lite, PR9) ---- */
#define SYS_WATCHDOG_REGISTER 100 /* sys_watchdog_register(period_ms): 0=off */
#define SYS_WATCHDOG_PING     101 /* sys_watchdog_ping(): feed the watchdog */

/* ---- resource quotas (PR10): calling thread only ---- */
#define SYS_SETQUOTA      102 /* setquota(quota_us, period_us): 0 quota=unlimited */
#define SYS_SETMEMLIMIT   103 /* setmemlimit(limit_kib): 0=unlimited */
#define SYS_SHM_STAT      104 /* shm_stat(id, pages*, owner_pid*): segment info */
#define SYS_SHM_DETACH    105 /* shm_detach(id): unmap + drop attach ref */

/* ---- hybrid scheduler (synthesis_scheduler.md) ---- */
#define SYS_SETQOS        106 /* setqos(qos): calling thread's QoS class */
#define SYS_SET_DEADLINE  107 /* set_deadline(runtime_us, deadline_us, period_us): 0=clear */
#define SYS_SET_FOREGROUND 108 /* set_foreground(pid): window-server focus hint */
#define SYS_FUTEX         109 /* futex(op, uaddr): owner-aware lock (§8)  */
#define SYS_SETQOS_MAX    110 /* setqos_max(pid, qos): raise a ceiling (§7.3) */

/* ---- socket API completion ---- */
#define SYS_SOCKET_SENDTO    111 /* sendto(fd, buf, len, addr, addrlen) */
#define SYS_SOCKET_RECVFROM  112 /* recvfrom(fd, buf, max, addr, addrlen*) */
#define SYS_SOCKET_SHUTDOWN  113 /* shutdown(fd, how) */
#define SYS_SOCKET_GETSOCKNAME 114 /* getsockname(fd, addr, addrlen*) */
#define SYS_NTP_SYNC        115 /* ntp_sync(server, port, timeout_ms, *offset_us) */
#define SYS_ARP_RESOLVE     116 /* arp_resolve_if(ifname, ip_be32, mac[6]) */
#define SYS_ICMP_PROBE      117 /* icmp_probe(dst, ttl, timeout_ms, *src_out, *rtt_us) */
#define SYS_POLL            118 /* poll(fds, nfds, timeout_ms) */

#define __SYS_LAST       119   /* one past the highest number */

/* File descriptor flags (for fcntl F_GETFL / F_SETFL). */
#define O_NONBLOCK        04000

/* fcntl commands. */
#define F_GETFL           3
#define F_SETFL           4

#endif
