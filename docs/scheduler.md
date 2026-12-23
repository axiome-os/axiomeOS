# Hybrid CPU scheduler

Implementation of `osdev_wiki/synthesis_scheduler.md` (the design doc).
Kernel code lives in `kernel/sched.c` / `kernel/sched.h`, with the pure
policy core in `kernel/sched_policy.h` (shared with the host test
`tests/sched_policy_test.c`).

## Mapping design -> code

| Design | Implementation |
| --- | --- |
| §4 three classes, strict order | `fair_pick()` in `sched_policy.h`: Deadline (EDF, unthrottled) > Fair (hierarchical EEVDF) > Idle; per-CPU idle thread is the final fallback |
| §5 deadline reservations + CBS | `struct dl_ent`, `sched_dl_*` helpers; admission density `sum(Q/D)/c <= 0.80` with per-application cap 0.50 (`SCHED_DL_APP_MAX_PPM`); `sched_set_deadline()`, `SYS_SET_DEADLINE` (CAP_RESOURCE, µs args, runtime 0 clears) |
| §5.3 partitioning | Reservations never migrate or steal; admission picks the affine CPU with most headroom; budgets scaled by `cpu->capacity` |
| §6.1-6.3 hierarchy + EEVDF | Per-CPU `fair_cpu_state`: QoS bucket entities (weights 8/4/2/1), application-group entities (weight 1, foreground 2), thread entities (embedded `fair_ent` in `struct thread`). Each level is an RB tree ordered by vdeadline with augmented subtree min-vruntime, weight/weighted sums and min-slice (`rb_insert`/`rb_erase`, `fair_pick_hierarchy`); virtual times are rebased at 2^48 for wrap safety |
| §6.2 QoS weights/slices | Interactive 8/1 ms, Default 4/3 ms, Utility 2/6 ms, Background 1/12 ms |
| §6.4 sleep/wake | `fair_detach_locked` saves lag per level; `fair_place_locked` re-enters scaled by `(W+w)/W`, credit clamped to one slice, debt kept; wakeup preemption via `fair_wakeup_preempts_locked` with the 0.5 ms minimum run |
| §6.5 group slices | Bucket/group slice = shortest runnable-child slice, refreshed on every pick |
| §7.1 untagged bursts | Decaying run-before-sleep average shortens the slice only (floor 1 ms), never the weight |
| §7.2 foreground | `sched_set_foreground()` / `SYS_SET_FOREGROUND` (CAP_SYS_ADMIN) doubles the focused group's weight in its bucket |
| §7.3 self-promotion limits | Per-thread `qos_max` ceiling: SYSTEM services Utility, user applications Default (set at exec/spawn, inherited across fork); `SYS_SETQOS` refuses requests above it |
| §8 donation | `sched_donate_block/unlock` from `mutex_lock/unlock` and the xHCI mutex: transitive, cycle-checked (bounded walk, deadlock reported), owner charged to donor, READY owner migrates to the donor's CPU (deadline owners never move) |
| §9.1-9.2 per-CPU queues, wakeup placement | Existing per-CPU runqueues; `sched_choose_cpu_for`: prev CPU if idle, idle cache-sharer, least-loaded affine |
| §9.1 cross-CPU shares | Every 32 ms one CPU reconciles bucket and group virtual times toward the weighted global average (bounded snapshot, revalidated per-CPU under each rq lock; approximate by design) |
| §9.3 balancing | Switch-tail steal when idle; periodic 4 ms in-domain / 32 ms cross-domain; recently-run threads (<4 ms) moved only on significant imbalance (>=3) |
| §9.4 migration lag | `sched_migrate_to` detaches (saves lag) on the source and places on the target |
| §10 core types | `cpu->capacity` from CPUID hybrid topology (leaf 7 bit 15 + leaf 0x1A core type; performance 1024, efficiency 704 starting tune), probed per AP at entry; utilization EMA, >80% moves up to performance cores, <60% projected fits efficiency cores; Background prefers efficiency; on battery (power-state API, AC by default) light work packs onto busy cores |
| §11.2 pick loop | `rq_pick_locked`: deadline tree (EDF, budget-gated) then hierarchical fair pick with the donation resolve/set-aside walk |
| §11.3 when it runs | Block/yield/exit, wakeup preemption, 1 ms tick for slice/budget expiry (skipped when only one thread is runnable; an idle CPU defers its tick to the 4 ms balance cadence, `apic_timer_idle_defer`, so idle APs stop waking from HLT 1000×/s) |

`vruntime` is charged in virtual nanoseconds (`delta * 1024 / weight`)
at tick, switch-out and wakeup-preemption checks, stamped per thread
(`last_charge_ns`), so partial slices bookkeep continuously. Slices
are granted in timer ticks at switch-in (`sched_run_quantum`).

## Tests

- Host: `make test` includes `sched_policy_test` — QoS shares
  (80/20, 66.7/33.3 within 2%), group hierarchy (50/50 regardless of
  thread count), slice inheritance, CBS wakeup rules, density/App
  admission, lag clamp/scaling, utilization hysteresis.
- In-OS: `schedtest fair|equal|limits|dl` (`userspace/schedtest.c`).
  `fair` reads QoS bucket virtual runtimes from `/proc/smp` before and
  after a Default-vs-Background spin pair and reports the Background
  bucket share (~20%).
- Boot/regression: `tests/serial_harness.py` (shell, FS, net).

## Bring-up switches

Kernel cmdline (axboot.cfg) toggles, all default on, for bisecting
responsiveness reports on real hardware:

| Option | Effect |
| --- | --- |
| `tscdeadline=0` | force the periodic APIC timer (no one-shot wake arming) |
| `hybrid=0` | disable core-type placement (use every CPU equally) |
| `schedfg=0` | disable foreground group weighting |

The boot log prints the active policy (`Sched: policy tscdeadline=…
hybrid=… fg=…`).

## Deliberate adaptations and limits

- Donors stay BLOCKED (existing kernel wait machinery) instead of
  remaining on the pick queue as in the §11.2 sketch; the owner runs
  on the donor's effective context and is charged to the donor, which
  is the §8 semantic. Donation sources are kernel mutexes only:
  axiome IPC has no identifiable owner (queued messages), and there
  are no owner-aware userspace locks/futexes yet.
- Group entities per CPU come from a fixed 64-slot pool (storage bound
  only; the reserved overflow slot absorbs exhaustion so a pick never
  fails). The tree walk carries a depth cap as a safety net against a
  corrupt tree hanging the CPU.
- No DVFS governor: capacity scales deadline budgets (§5.3's "or scale
  budgets to match") and core-type placement uses the capacity field;
  frequency is not managed. Battery state has no ACPI driver yet, so
  the §10 packing policy is behind an API that defaults to AC.
- `sched_set_priority()` is a compat shim (<=0 Idle, 1 Default,
  >=2 Interactive clamped to the ceiling); there are no in-tree
  callers. No SCHED_FIFO/RR compatibility layer (§13 Q1).
