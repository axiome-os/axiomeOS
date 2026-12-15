# AxiomeOS kernel bugcheck subsystem

Terminal handling for unrecoverable kernel failures. **The screen is for
communicating the failure; the serial port is for understanding it.**

## Behaviour

On a fatal kernel error (`kernel_panic()`, `BUG_ON()`, or a kernel-mode
CPU exception) the kernel enters the bugcheck state:

1. Capture registers (GP + CR0/2/3/4), fault address, CPU id, and a
   validated snapshot of the current thread into static storage.
2. Emit a one-line marker on COM1 with direct, bounded port I/O (never
   via `printk` — its lock may be held by the faulting context).
3. Load the kernel CR3 (kernel mappings are present in every root).
4. Stop the other CPUs via `IPI_VECTOR_STOP`, waiting at most ~200 ms
   per bugcheck for acknowledgements. A CPU wedged with IRQs off never
   acks; the handler proceeds without it.
5. Emit the full serial report: code, message, subsystem/component,
   vector + error code, RIP/RSP/RBP/RFLAGS, CR0–CR4, fault address, CPU,
   thread, GP register dump, stack trace (when available), and the tail
   of the in-memory kernel log ring.
6. Render the on-screen bugcheck with direct framebuffer writes
   (independent of the normal console/compositor; mirrors into the
   virtio-gpu backing when virtio-gpu owns the scanout). `debug=0`
   shows the friendly production screen with the boot logo;
   `debug=1` shows the detailed developer screen.
7. Halt. PR10 adds: crash dump to the axfs2 root partition, a
   notice delay, then automatic restart.

Secondary faults during bugcheck handling print one line
(`SECONDARY FAULT DURING BUGCHECK`) and halt in place — the handler
never recurses into capture/reporting.

## Configuration

| Knob | Effect |
| --- | --- |
| `debug=0` (default) | Friendly on-screen bugcheck; **full** serial diagnostics |
| `debug=1` | Detailed on-screen bugcheck; **full** serial diagnostics |

`debug=` never reduces serial output. Later phases add `watchdog=`,
`hungtask.`, `oom.`, `lockdebug.` (the last follows `debug=1`).

## Bugcheck codes

Software codes are small constants (`AX_BUGCHECK_PANIC=0x1`,
`AX_BUGCHECK_ASSERT=0x2`, …). CPU exceptions use
`0x1000 + vector`, printed as `AX_BUGCHECK_0x%08X`.

## Testing

Stack traces are symbolized from a build-time generated table
(`tools/mkallsyms.py`, two-pass link). `WARN_ON(c)` / `WARN_ONCE(c)` /
`WARN(msg)` print a rate-limited warning with a stack trace and return;
`BUG_ON(c)` is fatal. WARN-only by design — escalating is the caller's
decision.

## Watchdog + hung-task detector (warn-only by default)

A kernel thread checks the main-loop heartbeat, per-CPU timer-tick
progress, and threads blocked in uninterruptible kernel waits
(`mutex`, kernel-suspend) past `hungtask.timeout` (default 120 s).
Detections print `WARNING:` lines with stack traces; `watchdog=`,
`watchdog.timeout=`, `hungtask.timeout=` tune them, and
`watchdog.panic=1` / `hungtask.panic=1` opt into bugcheck escalation.
Counters and per-thread blocked state are in `/proc/watchdog` and
`/proc/<pid>/status` (`BlockedOn`/`BlockedForSec`).

## OOM killer

There is no swap. When frame allocations fail (`pmm_oom_pending`) and
free memory drops below 10%, the watchdog thread picks the largest
eligible user thread by resident size (computed by walking its page
tables; `/proc/<pid>/status` shows `VmRSSKiB`) and SIGKILLs it, one
victim per ~5 s scan. PID 1, kernel threads and protected threads are
never chosen; `ROLE_SYSTEM` (root apps) is eligible. `oom.kill=0`
disables, `oom.panic=1` bugchecks if pressure is critical with no
eligible victim. `/bin/hog` is the test program (mmap-and-touch until
refused, then hold).

`bugtest=panic`, `bugtest=div0`, `bugtest=warn` or `bugtest=hung` on the kernel command line
(`config/axboot.cfg`) spawns a thread that deliberately faults a few
seconds after boot — `panic` exercises `bugcheck_fatal`, `div0`
exercises the kernel-exception path (vector 0). Verified in QEMU for
both screen modes, GOP and virtio-gpu scanout.

## Machine checks (MCE)

Per-CPU MCA enable at APIC init (CPUID-gated; silent no-op without
MCA). `#MC` decodes all banks: corrected errors are counted/cleared,
uncorrectable errors poison the frame in the PMM (bad-page offlining —
poisoned frames are never freed back), a user owner gets SIGBUS, and
kernel-owned/addressless errors bugcheck as
`AX_BUGCHECK_MEMORY_ERROR`. Counters live in `/proc/watchdog`.
PCIe AER and ACPI CPER/BERT parsing are not implemented (no AER-capable
device path exists yet).

## Lockdebug-lite (`debug=1`)

Active only when `debug=1`. Spinlock acquisitions are recorded in a
bounded registry (owner thread + held-since stamps live in the
registry, keeping `spinlock_t` at its load-bearing 4-byte size).
Nesting edges feed a lock-order graph checked for cycles on every
acquisition (`lockdep-lite: circular lock ordering`), the watchdog
warns about locks held over 5 s, and hung-task reports walk mutex
owner chains to print wait cycles. This is deliberately not full
lockdep: no lock classes, no proofs, 64-lock/64-thread tables.
`bugtest=lockcycle` and `bugtest=hung` exercise both detectors.

## Heartbeat supervision (PR9)

User threads arm a period with `sys_watchdog_register(ms)` (0 disarms)
and feed it with `sys_watchdog_ping()`; the watchdog thread SIGKILLs
threads that miss their deadline, after which init's restart policy
applies as for any crash. `/etc/axiome-init.conf` units may declare
`watchdog_ms=…` (documented/logged by init; enforcement is in-kernel).
Kernel-thread liveness uses zombie detection (the fbflush thread
blocks idle legitimately): a dead fbflush is respawned by the watchdog.
`/bin/wdtest <ok|stall>` is the test program.

## What bugcheck may not use

No heap, no PMM, no scheduler, no mutexes/spinlocks, no VFS, no
`printk`, no `fb_flush`, no syscalls. The faulting context may have any
of those wedged. Everything is static storage + direct port/MMIO writes.
