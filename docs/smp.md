# axiomeOS SMP Implementation

> Status: Phase 1 (CPU discovery), Phase 2 (Local APIC abstraction),
> Phase 3 (AP start orchestration + trampoline handoff),
> Phase 4 (per-CPU infrastructure: `cpu_local`, GS-based CPU
> access, per-CPU interrupt state), Phase 5 (Synchronization:
> spinlocks with IRQ-safe variants, mutex, locking rules),
> Phase 6 (per-CPU runqueues, per-CPU idle threads, affinity,
> task migration, work stealing) and Phase 8 (topology
> structures: NUMA node table) are implemented (see
> "Implemented in Phase 3", "Implemented in Phase 4",
> "Implemented in Phase 5", "Implemented in Phase 6",
> "Implemented in Phase 8" and "Known limitations"). The
> local APIC is switched to x2APIC mode when the CPU
> supports it (see "Implemented in Phase 2").

axiomeOS is a freestanding x86_64 kernel (UEFI boot, long mode). This document
describes the Symmetric Multiprocessing (SMP) design and the parts already
implemented.

## Goals and constraints

- Enable the kernel to discover, enumerate, and manage multiple logical
  processors; run kernel and user workloads concurrently on them.
- Do not hardcode the processor count; do not use APIC IDs as array indexes.
- Single-CPU mode must remain fully functional (no MADT/CPUID ⇒ synthetic
  BSP with logical ID 0).
- Do not duplicate existing kernel subsystems (GDT/IDT, APIC timer, memory
  manager, scheduler, context switching). Integrate with them.
- All synchronization and per-CPU data must follow the kernel conventions
  (snake_case, `g_`/`s_` globals, 4-space indent, K&R braces, 100-column
  lines, C11, no host allocation in kernel code).

## Implemented in Phase 1

### CPU discovery (MADT)

`kernel/acpi.{c,h}` now parse the correct MADT interrupt-controller entry
types (ACPI 6.x Table 5.21) instead of the previous incorrect set:

| Type | Value | Meaning |
|------|-------|---------|
| Processor Local APIC | 0x00 | one logical processor (uid, apic_id, flags) |
| I/O APIC | 0x01 | unchanged |
| Interrupt Source Override | 0x02 | remap legacy ISA IRQ -> GSI |
| Non-maskable Interrupt Source | 0x03 | skipped |
| Local APIC NMI | 0x04 | parsed (length checked), not yet used |
| Local APIC Address Override | 0x05 | stored, accessor `acpi_lapic_addr_override()` |
| I/O SAPIC | 0x06 | skipped |
| Local SAPIC | 0x07 | skipped |
| Platform Interrupt Sources | 0x08 | skipped |
| Processor Local x2APIC | 0x09 | x2APIC ID, matched to the CPU by UID |
| Local x2APIC NMI | 0x0A | parsed (length checked), not yet used |

Unknown types are skipped using their declared length. Individual entry
lengths are validated against the expected structure size. MADT table
checksum/signature validation is unchanged.

Collected entries are exposed via:

```c
int  acpi_cpu_count(void);
int  acpi_cpu_get(int idx, struct acpi_cpu_entry *out);
```

`struct acpi_cpu_entry` carries `uid` (ACPI processor UID; never assumed to
equal the APIC ID), `apic_id`, `flags` (bit 0 = enabled), `x2apic_id`, and
`x2apic`.

Interrupt Source Override entries also populate the legacy IRQ -> GSI table
(used by `acpi_iso_lookup()`).

### Logical CPU registry

`kernel/cpu.{c,h}` builds the logical CPU inventory:

```c
typedef uint32_t cpu_id_t;

enum cpu_state {
    CPU_DISCOVERED, CPU_STARTING, CPU_INITIALIZING,
    CPU_ONLINE, CPU_STOPPING, CPU_OFFLINE, CPU_FAILED
};

struct cpu_info {
    cpu_id_t logical_id;   /* contiguous, BSP == 0 */
    uint32_t apic_id;      /* hardware APIC ID (0xFF if none) */
    bool is_bsp;
    bool enabled;         /* from MADT flags (bit 0) */
    bool online;
    uint32_t features;   /* CPUID feature bits (BSP only in Phase 1) */
    uint32_t x2apic_id;
    bool x2apic;
    enum cpu_state state;
};
```

API: `cpu_init()`, `cpu_count()`, `cpu_get(logical_id)`,
`cpu_by_apic_id(apic_id)`, `cpu_first()`.

`cpu_init()` is called from `kmain()` right after `acpi_init()`. With no
MADT CPUs it synthesizes a single BSP (single-CPU mode preserved).

### CPUID feature discovery

On the BSP only (other CPUs run their own CPUID during AP startup). Collected
bits (stored in `struct cpu_info.features`):

- `CPUF_APIC` — CPUID.01H:EDX[9]
- `CPUF_X2APIC` — CPUID.01H:ECX[21]
- `CPUF_XSAVE` — CPUID.01H:ECX[26]
- `CPUF_SSE` — CPUID.01H:EDX[25]
- `CPUF_FPU` — CPUID.01H:EDX[0]

Diagnostics use the `[ SMP ]` prefix, e.g.:

```
[ SMP ] ACPI MADT discovered 2 logical processors
[ SMP ] CPU 0 (apic_id=0) online=1
[ SMP ] CPU 1 (apic_id=1) online=1
[ SMP ] 2/2 processors online
[ SMP ] BSP CPUID features=0x19
```

## Implemented in Phase 2

`kernel/apic.{c,h}` now expose one common APIC abstraction API regardless
of the underlying APIC mode (xAPIC MMIO or x2APIC MSRs):

```c
uint32_t apic_get_id(void);
void apic_send_ipi(uint32_t destination, uint8_t vector);
void apic_send_init(uint32_t destination);
void apic_send_startup(uint32_t destination, uint8_t vector);
void apic_send_eoi(void);
int  apic_x2apic_mode(void);
void apic_enable_x2apic(void);
```

- xAPIC (default): IPI/INIT/Startup are issued through the ICR command
  registers (0x300/0x310); EOI through offset 0xB0.
- x2APIC (when the CPU supports it, CPUID.01H:ECX[21]): the local APIC is
  switched to x2APIC mode via the IA32_APIC_BASE MSR EXTD bit, and the same
  API uses the x2APIC MSRs (ICR at MSR offset 0x830, EOI at 0x80B, local
  APIC ID at 0x802). `apic_init()` now calls `apic_enable_x2apic()`
  when the CPU supports x2APIC, so IPI commands are dispatched through the
  x2APIC ICR (destination ID in bits 32-63) instead of the xAPIC ICR
  destination field.

IPI vector numbers reserved for the SMP IPI subsystem (vectors 0x00-0x1F
are exceptions, 0x20-0x2F legacy IOAPIC IRQs, 0x30-0x33 xHCI, 0x40-0x43
virtio-net MSI-X; these are free):

| Constant | Vector | Meaning |
|-----------|--------|---------|
| `IPI_VECTOR_RESCHEDULE` | 0x34 | Reschedule IPI (scheduler coordination / task migration) |
| `IPI_VECTOR_TLB_SHOOTDOWN` | 0x35 | TLB shootdown IPI (page table invalidation) |
| `IPI_VECTOR_GENERIC` | 0x36 | Generic IPI (future kernel subsystems) |

Handler installation for these vectors happens with the per-CPU
infrastructure (Phase 4).

## Implemented in Phase 3 (AP start orchestration)

`kernel/ap_start.{c,h}` add the per-AP startup records and handshake:

```c
enum ap_state { AP_OFFLINE, AP_STARTING, AP_INITIALIZING,
                  AP_ONLINE, AP_FAILED };

struct ap_startup_data {
    cpu_id_t logical_id;
    uint32_t apic_id;
    enum ap_state state;
    uint64_t stack_top;
};

void ap_start_bsp(void);
void ap_entry(struct ap_startup_data *startup);
void ap_ap_entry(void);
```

- `ap_start_bsp()` runs from `kmain()` after the APIC/IOAPIC are up.
  Single-CPU mode is a no-op (`cpu_count() < 2`).
- For each non-BSP CPU: the record is set to `AP_STARTING`, an INIT
  IPI is sent to the CPU's APIC ID, then a startup (SIPI) IPI is sent
  with vector = trampoline page number. The SIPI start page must be
  below 1 MiB (the `000VV000h` address form requires it).
- The trampoline image (`ap_trampoline` / `ap_trampoline_end`,
  `kernel/arch/x86_64/ap_trampoline.S`) is copied into a fresh
  physical page below 1 MiB via `pmm_alloc_frames_below(1, 0x100000)`.
  The PMM no longer reserves the low 1 MiB (frame 0 stays used).
- Each AP also gets a stack page in low memory; the stack top is
  recorded in its startup record.
- The BSP waits (bounded spin budget) for the record to leave
  `AP_STARTING`; a timeout marks the record `AP_FAILED` without
  blocking the remaining APs.
- State transitions use explicit ordering: release store on
  advance, acquire load when waiting.
- `ap_entry(struct ap_startup_data *startup)` is the long-mode C
  entry for an AP: it advances the record through
  `AP_INITIALIZING` to `AP_ONLINE` and marks the CPU schedulable
  (`CPU_SCHEDULABLE`). `ap_ap_entry()` finds the current CPU via
  CPUID leaf 1 (EBX[31:24] = initial APIC ID) and dispatches to the
  record.
- The real-mode -> long-mode handoff is implemented in
  `kernel/arch/x86_64/ap_trampoline.S`. The stub (running on the
  AP in real mode at the trampoline page) loads the kernel GDT
  copy (copied to 0x5000 by `ap_install_low_gdt()` in
  `kernel/ap_start.c`), installs the kernel page tables on the AP
  (CR3 = physical PML4 base, CR4.PAE, EFER.LME, CR0.PG|PE), and
  then performs the same mode handoff as `boot.S`: push selector
  0x18 (kernel GDT entry 3), push the full 64-bit long-mode
  continuation address (`ap_long_cont`), `lretq`. The
  `.code64` continuation reloads the data segments, runs the call
  on a temporary low stack, and calls `ap_ap_entry()`.
  `ap_ap_entry()` switches `rsp` to the per-AP stack recorded in
  the startup record before dispatching to `ap_entry()`.
- `ap_entry()` now performs the per-AP long-mode initialization
  that is possible immediately after the handoff: it re-installs
  the kernel GDT and IDT in long mode (mirroring the boot.S
  handoff tail, via `gdt_ptr_64`/`idt_ptr`), sets the GS base
  for the AP's logical CPU (`cpu_gs_set()`), and initializes the
  AP's local APIC (`apic_init()` + `apic_timer_start(0)`).
  Per-AP TSS setup and the C runtime boot are still later
  phase work.

## Implemented in Phase 4 (per-CPU infrastructure)

`kernel/cpu.{c,h}` add the current-CPU access and per-CPU
interrupt state:

```c
struct cpu_info {
    /* per-CPU interrupt state (Phase 4) */
    uint32_t irq_enabled;   /* bit 0: IF set */
    uint32_t irq_pending;   /* count of pending (asserted) interrupts */
    uint32_t irq_nesting;   /* IRQ nesting depth on this CPU */
};

struct cpu_info *cpu_local(void);
void cpu_gs_install(void);
void cpu_gs_set(uint32_t logical_id);
bool cpu_irq_enable(struct cpu_info *ci);
bool cpu_irq_disable(struct cpu_info *ci);
uint32_t cpu_irq_get_enabled(const struct cpu_info *ci);
void cpu_irq_set_pending(struct cpu_info *ci, uint32_t count);
uint32_t cpu_irq_get_pending(const struct cpu_info *ci);
void cpu_irq_nest_enter(struct cpu_info *ci);
void cpu_irq_nest_leave(struct cpu_info *ci);
uint32_t cpu_irq_nesting(const struct cpu_info *ci);
```

- `cpu_gs_install()` / `cpu_gs_set(id)` set the IA32_GS_BASE MSR
  (index 0xE9) to the slot address of logical CPU `id`, so the GS
  base resolves to that CPU's registry record; the current CPU
  (logical 0 for now) is recorded in `g_current_cpu`.
- `cpu_local()` returns the current CPU's `struct cpu_info *`
  (the record selected by the installed GS base); passing NULL
  to the `cpu_irq_*` accessors targets the current CPU.
- The IRQ accessors get/set the per-CPU interrupt state (IF on
  `irq_enabled` bit 0, pending count, nesting depth).

## Implemented in Phase 5 (Synchronization)

`kernel/spinlock.h` provides the synchronization primitives:

```c
typedef struct { volatile int locked; } spinlock_t;
typedef struct { spinlock_t lock; int count; } mutex_t;

#define SPINLOCK_INIT {0}
#define MUTEX_INIT {SPINLOCK_INIT, 0}

void spin_lock(spinlock_t *lock);
void spin_unlock(spinlock_t *lock);
int  spin_trylock(spinlock_t *lock);
unsigned long spin_lock_irq(spinlock_t *lock);
void spin_unlock_irq(spinlock_t *lock, unsigned long flags);

void mutex_lock(mutex_t *m);
void mutex_unlock(mutex_t *m);
int  mutex_trylock(mutex_t *m);
unsigned long mutex_lock_irq(mutex_t *m);
void mutex_unlock_irq(mutex_t *m, unsigned long flags);
```

- Spinlocks use GCC atomic builtins with explicit ordering
  (`__sync_lock_test_and_set` / `__sync_lock_release`).
- A mutex is a spinlock plus a recursive count: the spinlock is
  released only when the last holder unlocks.
- IRQ-safe critical sections save/restore the interrupt state
  through the HAL (x86: pushfq/cli + popfq; ARM64: DAIF).

## Implemented in Phase 6 (Scheduler integration)

`kernel/sched.{c,h}` now run threads on per-CPU runqueues instead
of one global ready list:

```c
struct cpu_runqueue {
    struct thread *head;
    struct thread *tail;
};

int  sched_set_affinity(struct thread *t, cpu_id_t cpu);
cpu_id_t sched_get_affinity(struct thread *t);
struct thread *sched_steal_work(void);
```

- Each `struct thread` carries the owning logical CPU
  (`t->cpu`); spawned threads inherit the current CPU.
- A runqueue holds the READY threads of one logical CPU
  (intrusive list through `t->next`/`t->prev`).
- One idle thread per online logical CPU is created in
  `sched_init()`; dispatch falls back to the idle thread of
  the current CPU.
- `sched_set_affinity(t, cpu)` moves a READY thread between
  per-CPU runqueues and notifies the target CPU with the
  reschedule IPI (task migration, vector 0x34).
- `sched_steal_work()` steals the head of another CPU's
  runqueue into the current thread's CPU runqueue.

## Implemented in Phase 7 (Memory management)

- `apic_send_tlb_shootdown()` (kernel/apic.c) sends the TLB
  shootdown IPI (vector `IPI_VECTOR_TLB_SHOOTDOWN` = 0x35) to
  every non-BSP CPU using the reserved IPI vector.
- The slab allocator (`kmalloc`/`kfree`) protects its free lists
  with a spinlock (`s_slab_lock`).
- The address-space model (vmm) already provides mapping/unmapping
  and virt/phys translation APIs; the "ack before reclaim"
  discipline for unmaps driven by the allocator is not yet wired.

## Implemented in Phase 8 (Topology structures)

`kernel/cpu.{c,h}` add lightweight NUMA topology structures:

```c
#define CPU_NUMA_MAX 8

struct numa_node {
    uint32_t first_cpu;
    uint32_t cpu_count;
};

uint32_t numa_node_count(void);
const struct numa_node *numa_node_get(uint32_t node);
uint32_t numa_node_of(uint32_t logical_id);
```

- Each `struct cpu_info` carries a `numa_node` index.
- The topology table is built from the CPU registry; for now all
  discovered CPUs share node 0 because no NUMA information is
  available from the MADT.

## Phase plan

| Phase | Deliverable |
|-------|-------------|
| 1 | CPU discovery (MADT + CPUID), logical CPU registry (done) |
| 2 | Local APIC abstraction (xAPIC, x2APIC, EOI, IPI: `apic_send_ipi`, `apic_send_init`, `apic_send_startup`), IPI vectors (reschedule / TLB shootdown / generic) (done) |
| 3 | AP startup: real-mode trampoline in low physical memory, INIT/SIPI protocol, per-AP init (GDT/IDT done; TSS/stack/C runtime pending), startup handshake with bounded timeouts and `CPU_FAILED` state (orchestration and handoff done; per-AP init partially done) |
| 4 | Per-CPU infrastructure: `cpu_local`, GS-based CPU access, per-CPU interrupt state/nesting (done) |
| 5 | Synchronization: atomics with explicit ordering, spinlocks (incl. IRQ-safe variants), mutex, locking rules (done) |
| 6 | Scheduler integration: per-CPU runqueues, per-CPU idle threads, affinity, task migration, work stealing (done) |
| 7 | Memory management: allocator synchronization (slab free lists), TLB shootdown IPI send, address-space model status (TLB shootdown ack protocol and address-space model still pending) |
| 8 | Advanced: topology structures, hotplug, NUMA, performance (topology structures done; hotplug, NUMA detail, performance pending) |

## Known limitations (Phase 1)

- CPU registry and MADT CPU entry storage are static arrays bounded at 64
  entries (`ACPI_CPU_MAX` / `CPU_MAX`); a dynamic registry is planned for a
  later phase.
- Only the BSP CPUID features are collected; per-CPU CPUID queries happen
  during AP startup (Phase 3).
- Local APIC NMI / Local x2APIC NMI entries are length-validated but not
  used yet.
- `online` is set from the MADT enabled flag; the AP startup handshake
  (Phase 3) drives the explicit `CPU_*` transitions.
- The Phase 3 trampoline handoff is in place (see "Implemented in
  Phase 3"), but the per-AP long-mode initialization (per-AP
  GDT/IDT/TSS, GS base, APIC programming) is still pending, so
  only the handoff and the `ap_entry()` dispatch are wired up;
  full AP bring-up (scheduler eligibility, per-CPU interrupts)
  follows in later phases.
- Verifying the multi-CPU handshake in QEMU requires a CPU that
  exposes x2APIC (e.g., `-cpu max`); the default QEMU CPU model
  does not, so the IPI delivery to the secondary CPUs does not
  work without it (see "Build and test").
- The GS base is installed for the current CPU only (logical 0
  for now); each AP must call `cpu_gs_set(apic_id)` when it
  comes online.
- Phase 7 is in progress: `apic_send_tlb_shootdown()` sends the
  reserved vector 0x35 (TLB shootdown) IPI to all non-BSP CPUs,
  and the slab allocator's free lists are protected by a spinlock.
  The full shootdown protocol (collect affected CPUs, wait for
  acknowledgment, then unmap/reclaim) and the address-space model
  status are documented under "Implemented in Phase 7".

## Build and test

Build with the system cross toolchain (no Nix required):

```
make          # kernel, bootloader, userspace, iso, disk
```

Boot in QEMU with N CPUs (serial output is the signal):

```
qemu-system-x86_64 -bios /usr/share/ovmf/OVMF.fd -cdrom build/axiome.iso \
    -m 512M -serial stdio -display none -smp 2 -cpu max
```

The `-cpu max` (or another x2APIC-capable CPU) is required for the
SMP startup handshake: the default QEMU CPU model does not expose
x2APIC, and the kernel switches the local APIC to x2APIC mode when
supported. Without it the IPI delivery to the secondary CPUs does
not work (the IPI command is then sent in xAPIC mode, which this
QEMU setup does not deliver to the target APIC).

The MADT in QEMU exposes the logical processors; verify the `[ SMP ]`
lines report the expected count and that a 1-CPU run still boots (synthetic
BSP).
