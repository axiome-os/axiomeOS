# axiomeOS — axdrivers Implementation Plan

> Driver kit plan for axiomeOS (based on the axdrivers architecture proposal).
>
> **Status:** Phase 1 (core: public ABI headers, registry, ID matching,
> lifecycle; legacy registry mirrored into the new model) — DONE.
> Phase 2 (Kernel SDK: kernel.h, pci.h/usb.h, module conversion) — DONE.
> Phase 3 (Resource Manager: resource records, MMIO/IRQ/DMA acquire/release) — DONE.
> Phases 4–7 — TODO.

**Goal:** build a standalone driver platform ("axdrivers") on top of the
current axiomeOS kernel: one driver model shared by the kernel and userspace
execution domains, a versioned C ABI, a device manager (registry, device
model, ID matching, lifecycle), a resource manager (MMIO/IRQ/DMA), a userspace
runtime, and a userspace service manager (axdriverd). Existing kernel drivers
are ported incrementally; nothing is rewritten up front.

**Status:** All phases TODO (see §5 for the phase breakdown).

---

## 1. Design constraints (accepted)

1. **Unified Driver Model** — kernel and userspace implement one interface
   (`struct axdrv_driver`, ops, device model). They are two domains of one ABI,
   not two driver systems.
2. **axdrivers-core knows nothing about concrete driver implementations.**
   Bus adapters (PCI/USB/VirtIO/ACPI) and class interfaces live above it.
3. **The KXT loader stays; `module` != `driver`.** A module may contain a
   driver, but a module is not a driver.
4. **Legacy compatibility is preserved.** Current `struct device`,
   `driver_register()` / `device_register()` registry API, `/Devices` and the
   devfs dispatch keep working; they become adapters over the new model.
5. **Boot-critical drivers stay kernel-space.** Interrupt controllers,
   timers, boot storage, memory controllers, PCI host bridge, USB host
   controller (at the initial stage), NVMe/SATA and e1000 (.kxt) do not
   require axdriverd.
6. **Userspace drivers see capability-based handles, never kernel pointers.**
   No `kmalloc()`, no direct HAL, no direct IRQ handler registration.
7. **IRQ handlers of userspace drivers never run in interrupt context.**
   Hardware IRQ → minimal kernel handling + EOI → driver event queue →
   userspace process wakeup → driver confirms the event.
8. **DMA v1 is kernel-managed.** Userspace gets only brokered, explicitly
   granted DMA buffers. Full isolation (IOMMU, interrupt remapping) is
   Phase 7.
9. **The kernel keeps the policy for resource grants.** axdriverd decides
   which driver to run; the kernel (or the capability checks behind the
   userspace broker) decides which resources a driver may use.
10. **Drivers depend on device class APIs, not on axiomeKernel internals.**

### 1.1 Kernel-space vs user-space domains

| Подсистема            | Предпочтительный domain          |
| --------------------- | -------------------------------- |
| Interrupt controllers | Kernel                           |
| Timer                 | Kernel                           |
| Boot storage          | Kernel                           |
| Memory controllers    | Kernel                           |
| PCI host bridge       | Kernel                           |
| USB host controller   | Kernel на начальных этапах       |
| HID device drivers    | User                             |
| Network drivers       | User при наличии безопасного DMA |
| Audio drivers         | User                             |
| GPU drivers           | Гибридный                        |
| Virtual devices       | User                             |

Главное архитектурное решение: ядро и userspace — это не две разные
драйверные системы, а два способа реализации одного интерфейса.

---

## 2. Current state (grounded in the tree)

### 2.1 Driver registry and matching

- `kernel/driver.h` defines `struct driver` with only four match fields
  (`vendor`, `device`, `pci_class`, `pci_subclass`) plus a `probe` callback;
  `DRV_ANY` (0xFFFF) is the wildcard.
- `kernel/driver.c`:
  - `driver_register()` prepends to a singly linked list; `driver_unregister()`
    unlinks (no reference counting).
  - `driver_probe_pci()` walks the list in order and selects the first
    driver whose match fields agree with the PCI device; that driver's
    probe runs, and if it returns `>= 0` the driver claims the device
    (`pdev->owner = d`) and prints a "DRV: %s bound to %x:%x" line.
  - `driver_probe_all()` probes every enumerated PCI function;
    `driver_rescan()` is the 12.9 hotplug re-scan (rebuilds the PCI list,
    preserves owners).
- `kernel/pci.h`: `struct pci_device` (bus/dev/func, vendor, device,
  class_code, subclass, prog_if, hdr_type, irq, bar[6], next, owner).

### 2.2 Kernel modules (.kxt)

- `kernel/module.c`: loader accepts only ET_REL x86_64 ELFs. It lays out
  SHF_ALLOC sections contiguously, copies PROGBITS, zeroes NOBITS, applies
  RELA relocations (R_X86_64_64 / PC32 / PLT32 / RELATIVE) and resolves
  undefined symbols by name against the `.ksymtab` export table.
- A module must define `module_init`; `module_exit` is optional.
  `module_unload()` calls the exit function, then unmaps the module pages
  and frees them.
- `kernel/ksyms.c`: `KSYM(sym)` records exported kernel symbols
  (printk, kmalloc, pci_*, driver_*, netdev_*, mbuf_*, hal_* ...).
- Current userspace tools: `userspace/kxtload.c`, `userspace/kxtunload.c`;
  `root_manifest.txt` embeds `System/Extensions/e1000.kxt`,
  `hello.kxt`; `userspace/init.c` loads `.kxt` from `/System/Extensions`.
- Built-in storage drivers (sata.c, nvme.c, virtio_net.c) are compiled into
  the kernel image via `AXIOME_BUILTIN_DRIVER` (see `kernel/Makefile`).

### 2.3 Device model and /Devices

- `kernel/driver.h`: `struct device` (name, major, minor, type,
  drv, priv, ops, next) with `struct dev_ops {read, write, mmap}`.
  Device registration: `device_register()`, `device_find()`,
  `device_enumerate()`.
- `kernel/devfs.c`: synthetic VFS mounted at `/Devices`. Lookup is by
  device name; read/write/mmap dispatch to `dev->ops`.
- `struct dev_node {kind, dev}` wraps each device for the VFS layer.

### 2.4 ioctl routing

- `kernel/syscall.c` `sys_ioctl()` (line ~364): fd must be a `FD_VNODE`;
  nodes with `priv` are routed to `aluminium_sys_ioctl` if the node is the
  Aluminium device, otherwise **every other node is hijacked by the DRM
  dispatcher** (`drm_sys_ioctl`). There is no generic per-device dispatch.

### 2.5 HAL

- C++ HAL (namespace `hal`), only C++ island in the kernel:
  - `hal::IMmio::map_phys(phys, size)` (`kernel/hal/hal_mmio.h`).
  - `hal::IIrqController::{register_handler, unregister_handler, dispatch,
    eoi, mask, route}` (`kernel/hal/hal_irq.h`).
  - `hal::ICpu`, `hal::ITimer`, `hal::IPortIo`, `hal::ISerial`
    (`kernel/hal/hal_cpu.h`, `hal_timer.h`, `hal_portio.h`, `hal_serial.h`).
- C shims for kernel C code: `kernel/hal/cshim.h`
  (`hal_irq_register`, `hal_irq_unregister`, `hal_irq_dispatch`, `hal_irq_eoi`,
  `hal_irq_mask`, `hal_irq_route`, `hal_mmio_map_phys`, ...).
- `kernel/hal/hal.h` binds the platform interfaces via `platform()`.

### 2.6 Capabilities

- `kernel/security.h`: `CAP_DRIVER` (1<<8), `CAP_RESOURCE` (1<<21),
  `CAP_SERVICE_MGMT` (1<<15) among others; role table (GUEST/USER/ADMIN/SYSTEM)
  and `sec_check_cap()`.
- Syscalls: `sys_getcap`, `sys_setcap` (cap grant is admin-gated).

### 2.7 Userspace process support

- Existing syscalls: `fork`, `execve`, `spawn_cmd`, `waitpid`,
  `getcap`/`setcap`, `exit`.
- Userspace libc + dynamic loader (`kernel/dynlink.c`, `Userspace/libc`).

### 2.8 Existing device classes

- GFX: `kernel/drm/` (dumb/KMS/GEM core), `kernel/drm/axw_dev.c`
  (AXW protocol device), `kernel/aluminium.c` (Aluminium API device).
- NET: `kernel/ethernet.c`, `tcp.c`, `udp.c`, `ipv4.c`, `netdev.c`,
  `dhcp.c`, `loopback.c`; drivers e1000 (kxt), virtio_net (builtin).
- HID/input: `kernel/input.c`, `kernel/keyboard.c`, `kernel/mouse.c`,
  `kernel/xhci.c` (USB host controller), `kernel/hid_boot.c`.
- BLOCK: `kernel/ide.c`, `kernel/sata.c`, `kernel/nvme.c`, `fat32.c`,
  `axiomefs.c`.
- USB: `kernel/xhci.c`.
- SERIAL: `ttyS0` device (driver.c), `kernel/serial.c`.
- AUDIO: none.

### 2.9 Kernel init order

`kernel/kernel.c`: `pci_init()` → gfx init → `net_init()` →
`driver_init()` → `devfs_init()` → `module_init_subsys()` →
`fat32_automount()` → axiomefs mount.
`driver_init()` registers the built-in drivers (ata-ide, xhci, vga) and the
static devices (zero, ttyS0, urandom), then calls `driver_probe_all()`.

---

## 3. Decisions

1. **Single repository.** The axdrivers tree is created at the repo root as
   `axdrivers/`. Kernel-domain code (axdrivers-k, axdrivers-core kernel
   halves, resource manager, bus adapters, class interfaces) is placed under
   `axdrivers/kernel/{core,bus,resource,classes}` and compiled into the
   kernel image through `kernel/Makefile`. Legacy kernel files stay in place
   and are refactored onto the new model — not duplicated.
2. **`module` != `driver`.** The KXT loader remains the loader; driver
   registration goes through the axdrivers-core registry. A module that
   contains a driver must unregister the driver (and run the device
   `remove()`) before the module pages are unloaded.
3. **Versioned ABI v1.** `AXDRV_ABI_VERSION 1`; fixed-width typedefs
   (`axdrv_device_id_t`, `axdrv_resource_handle_t`, `axdrv_session_t`);
   `struct axdrv_abi_header {uint32_t version; uint32_t size;}`. No
   `size_t`, no kernel pointers, no C++ objects in the public ABI.
4. **Legacy model preserved as adapters.** `struct device`,
   `driver_register()`/`device_register()`, `/Devices` name lookup and the
   devfs read/write/mmap dispatch keep working; they are re-implemented on top
   of `struct axdrv_device`.
5. **Matching.** New `struct axdrv_id` with `match_flags` (which id fields
   participate) plus an explicit priority; the most specific match wins.
   Per-bus id structs: PCI (VID/PID/class/subclass/prog-if), USB (VID/PID),
   ACPI/HID, etc.
6. **Lifecycle.** States: `DISCOVERED, MATCHED, STARTING, RUNNING,
   STOPPING, FAILED, REMOVED`. Ops: `probe`, `start`, `stop`, `remove`,
   `suspend`, `resume`. Devices have reference counting; `remove()`
   (device teardown) runs before a module is unloaded.
7. **Resource policy.** The kernel owns physical resources and grants them
   through capability checks / capability handles. Userspace drivers use
   the axdrivers-u broker (MMIO map over allowed ranges, IRQ subscribe,
   brokered DMA). IRQ delivery never calls a user-domain handler from the
   interrupt context.
8. **axdriverd reuses security caps.** Manifest permissions are validated
   by the SDK and checked against `CAP_DRIVER`, `CAP_RESOURCE`,
   `CAP_SERVICE_MGMT`; axdriverd picks drivers, the kernel grants resources.
9. **Class interfaces.** Each device class (GFX, NET, HID, BLOCK, AUDIO,
   USB, SERIAL) exposes one interface consumed by the OS services; drivers
   implement the class API, not kernel internals.

---

## 4. Target layout

```
axdrivers/
├── include/axdrivers/          # public ABI + per-domain headers
│   ├── abi.h                  # AXDRV_ABI_VERSION, fixed-width typedefs
│   ├── axdrv.h                # umbrella
│   ├── ids.h                  # struct axdrv_id, match flags
│   ├── driver.h               # struct axdrv_driver, ops, lifecycle states
│   ├── device.h               # struct axdrv_device
│   ├── resource.h
│   ├── mmio.h
│   ├── irq.h
│   ├── dma.h
│   ├── pci.h
│   ├── usb.h
│   ├── gfx.h
│   ├── net.h
│   ├── input.h
│   ├── block.h
│   ├── serial.h
│   └── kernel.h               # kernel-domain API for .kxt kernel drivers
├── kernel/
│   ├── core/                  # registry, device model, lifecycle, matching
│   ├── bus/                   # pci, usb, virtio, acpi bus adapters
│   ├── resource/              # mmio, irq, dma, pci config, port io
│   └── classes/               # gfx, net, hid, block, audio, serial
├── userspace/
│   ├── libaxdrivers/          # session, capability handles, event queue
│   └── axdriverd/             # service manager
├── tools/
│   ├── axdrv-build
│   ├── axdrv-pack
│   ├── axdrv-inspect
│   └── axdrv-test
├── examples/
│   ├── hello/
│   ├── pci/
│   ├── hid/
│   └── virtio/
└── docs/
```

Notes:

- The kernel build (`kernel/Makefile`) is extended to compile
  `axdrivers/kernel/**/*.c` (wildcard, like the existing `hal/*.cpp`).
- Userspace build gains `libaxdrivers` and `axdriverd`.
- `axdrivers/docs/` will hold architecture.md, kernel-drivers.md,
  userspace-drivers.md, resource-management.md, abi.md.

Device hierarchy (from the design; `bus_device` binds each abstract device
to its bus representation, `driver` to its driver, `parent` to the
containing device):

```
PCI Bus
 ├── Intel Ethernet Controller
 │    └── e1000 Driver
 │
 ├── USB Controller
 │    ├── USB Hub
 │    │    ├── Keyboard
 │    │    └── Mouse
 │    └── USB Storage
 │
 └── Display Controller
      └── GPU Driver
```

---

## 5. Phases

### Phase 1 — Core (axdrivers-core: device model, ID matching, lifecycle)

**Goal:** introduce the core registry/device model/lifecycle and matching;
keep the legacy API and `/Devices` working.

New files (created in this step):

- `axdrivers/include/axdrivers/abi.h`, `ids.h`, `driver.h`, `device.h`,
  `axdrv.h` — ABI types, `struct axdrv_id` with `match_flags`,
  driver ops (`probe`, `start`, `stop`, `remove`, `suspend`, `resume`),
  lifecycle states, `struct axdrv_device`.
- `axdrivers/kernel/core/axdrv_core.h`, `registry.c`, `matching.c`,
  `lifecycle.c` — driver + device registries (with reference counting
  for deregistration), id matching
  (`axdrv_id_match`, `axdrv_id_specificity`, `axdrv_driver_match`),
  device lifecycle (`axdrv_device_create/destroy`, state transitions,
  op dispatch helpers).

Modified files:

- `kernel/Makefile` — `-I$(REPO_ROOT)/axdrivers/include` and
  `AXDRV_CORE_SRCS := $(wildcard ../axdrivers/kernel/core/*.c)`.
- `kernel/driver.c` — the legacy registry is mirrored into the new core:
  `driver_register()`/`driver_unregister()` also register/unregister the
  wrapped `struct axdrv_driver`; `device_register()` also registers an
  `axdrv_device` (id = FNV-1a of the device name, `driver_data` points at
  the legacy device). `driver_probe_pci()` now selects the driver via
  `axdrv_driver_match()` (match_flags + priority) and, on a successful
  probe, registers an `axdrv_device` for the claimed PCI function
  (`bus = AXDRV_BUS_PCI`, `bus_device = struct pci_device`).
- `kernel/ksyms.c` — export the new core symbols for .kxt kernel drivers.

Exit criteria (verified with `make kernel` and a QEMU boot of
`build/disk.img`; legacy bindings "DRV: ... bound to ..." unchanged):

- `make kernel` passes; the core objects link into `kernel.elf`.
- The new core symbols are exported through `.ksymtab`
  (see `kernel/ksyms.c`).
- Matching goes through `axdrv_id_match`/`axdrv_id_specificity` and
  `axdrv_driver_match()` (specificity first, priority as tie-breaker).
- Remaining Phase 1 work: legacy drivers implement only the legacy
  `probe` (wired as the `probe` op of their `struct axdrv_driver.ops`);
  `start`/`stop`/`remove`/`suspend`/`resume` stay NULL (no legacy
  implementations exist). `remove()` ordering before module unload
  now runs for legacy drivers: `driver_unregister()` destroys the
  `axdrv_device`s owned by the driver first.
  `kernel/pci.c` still enumerates PCI functions without creating
  `axdrv_device` objects; `driver_probe_all()` now creates an
  `axdrv_device` for every enumerated PCI function (state
  DISCOVERED) even if no driver claims it.
- `/Devices` still lists only legacy devices; exposing `axdrv_device`s
  in `/Devices` needs the devfs dispatcher over the new device model
  (planned for Phase 2/3).

### Phase 2 — Kernel SDK (axdrivers-k)

**Goal:** give .kxt kernel drivers a stable public header set and move the
existing modules onto the new registration.

New files:

- `axdrivers/include/axdrivers/kernel.h` — kernel-domain API for .kxt
  kernel drivers (registration, device access, resource acquisition).
  Defines the `AXDRV_KERNEL_DRIVER(_name, _ids, _id_count, _ops)` macro
  for a static `struct axdrv_driver`.
- `axdrivers/include/axdrivers/pci.h` — PCI bus adapter accessors
  (`axdrv_pci_bus_device()`, `axdrv_pci_dev_id()`).
- `axdrivers/include/axdrivers/usb.h` — USB bus adapter accessors
  (`axdrv_usb_bus_device()`).

Modified files:

- `kernel/modules/e1000.c`, `sata.c`, `nvme.c`, `virtio_net.c`
  — register through the new driver API (`ids`, `ops`,
  `AXDRV_KERNEL_DRIVER` macro); keep the .kxt packaging (`-mcmodel=large`,
  `module_init`/`module_exit`). `hello.c` is unchanged (module
  without a driver entry).
- `kernel/modules/Makefile` — `-I$(REPO_ROOT)/axdrivers/include`.
- `kernel/driver.c` — bus adapter accessor implementations
  (`axdrv_pci_bus_device`, `axdrv_pci_dev_id`, `axdrv_usb_bus_device`);
  `driver_legacy_for_axdrv()` creates legacy `struct driver` entries for
  drivers registered through the new API only (so `pci_device.owner`
  tracking keeps working).
- `kernel/ksyms.c` — export the lifecycle dispatch helpers and the
  bus adapter accessors for .kxt modules.
- `axdrivers/include/axdrivers/driver.h`, `device.h` —
  `struct axdrv_driver.ids` is `const struct axdrv_id *` (ids are
  read-only input); declare the lifecycle dispatch helpers
  (`axdrv_driver_probe/start/stop/remove/suspend/resume`,
  `axdrv_device_create/destroy/set_state`).
- `axdrivers/kernel/core/registry.c` — `axdrv_driver_unregister()`
  destroys the devices owned by the driver first
  (`axdrv_device_destroy` → `remove` op), so `remove()` ordering holds
  for new-API drivers too.

Conversions per module (e1000, sata, nvme, virtio_net):

- the legacy `static struct driver` is replaced by an explicit
  `static const struct axdrv_id <name>_ids[]` (match flags select the
  participating id fields), a `struct axdrv_driver_ops` whose `probe`
  is an adapter over the legacy probe (the adapter extracts the
  `struct pci_device` from `dev->bus_device`), and the driver is
  declared with `AXDRV_KERNEL_DRIVER(...)`.
- registration goes through `axdrv_driver_register()`; the module
  `module_exit` path unregisters via `axdrv_driver_unregister()`.

Exit criteria:

- e1000/hello still load as .kxt and bind to PCI devices via the new
  matching; SATA/NVMe/virtio_net register via the new API; network stack
  still works.

### Phase 3 — Resource Manager

**Goal:** central MMIO/IRQ/DMA/PCI-config/port-I/O management with ownership
and cleanup on `remove()`.

New files:

- `axdrivers/include/axdrivers/resource.h` — `struct axdrv_resource`
  (kind, bus, offset, size, state, handle), resource registry
  (`axdrv_resource_create/register/unregister/find_by_id/destroy`),
  and device-held resource helpers
  (`axdrv_device_add_resource`, `axdrv_device_remove_resource`,
  `axdrv_device_release_all_resources`).
- `axdrivers/include/axdrivers/mmio.h` — `axdrv_mmio_map()` /
  `axdrv_mmio_release()` (BAR mapping on top of the `hal_mmio_map_phys`
  shim).
- `axdrivers/include/axdrivers/irq.h` — `axdrv_irq_acquire()` /
  `axdrv_irq_release()` (irq line routing + handler registration on top
  of `hal_irq_register`/`hal_irq_route`).
- `axdrivers/include/axdrivers/dma.h` — `axdrv_dma_alloc()` /
  `axdrv_dma_release()` (frame allocation via `pmm_alloc_frames` and
  mapping via `vmm_mmap_phys`).
- `axdrivers/kernel/resource/` — registry + record release dispatch
  (`resource.c`), MMIO (`mmio.c`), IRQ (`irq.c`), DMA (`dma.c`).

Modified files:

- `axdrivers/include/axdrivers/device.h` — `struct axdrv_device`
  already carries `resources` / `resource_count`; the resource manager
  fills and clears them.
- `axdrivers/kernel/core/lifecycle.c` —
  `axdrv_device_destroy()` releases all device resources
  (`axdrv_device_release_all_resources()`) before the device is freed.
- `kernel/ksyms.c` — export the resource manager symbols.
- `kernel/Makefile` — compile `../axdrivers/kernel/resource/*.c`.

Conversions/notes:

- MMIO: the x86 `hal_mmio_map_phys` shim identity-maps in the
  bootstrap PDP and has no unmap, so `axdrv_mmio_release()` only drops
  the handle (documented in `mmio.h`).
- IRQ: the vector is the irq line itself; `axdrv_irq_acquire()` routes
  the line via `hal_irq_route()` and registers the handler with
  `hal_irq_register()`.
- DMA: buffers are allocated with `pmm_alloc_frames()`, mapped with
  `vmm_mmap_phys()`, and released by unmap + `pmm_free_frames()`.
- PCI config access goes through the existing `pci_read*` /
  `pci_write*` kernel API and port I/O through the portio shims;
  those kinds are declared in `struct axdrv_resource.kind` but are
  stateless (no resource record needed).
- Acquires are idempotent: asking for the same MMIO range / IRQ line /
  DMA page count while a matching resource is in use returns the
  existing record instead of creating a duplicate
  (`axdrv_resource_find_in_use()`).

Exit criteria:

- Kernel drivers can map BARs/IRQ lines/DMA via the new API
  (`axdrv_mmio_map`, `axdrv_irq_acquire`, `axdrv_dma_alloc`).
- Resources are freed on `remove()`: `axdrv_device_destroy()` (and
  `axdrv_resource_destroy()`) release every resource of the device.
- Existing drivers keep working through the legacy paths (no legacy
  driver was converted in this phase).

### Phase 4 — Userspace Runtime

**Goal:** `axdrivers-u`: each userspace driver is its own process with a
session, capability handles, and event delivery.

New files:

- `axdrivers/userspace/libaxdrivers/` — session API
  (`axdrv_session_open/close`, `axdrv_device_get`), capability handles for
  MMIO/IRQ/DMA, event queue with wait/notify, broker calls into new kernel
  syscalls.
- New syscalls in `kernel/syscall.c` (+ libc wrappers in
  `userspace/libc/syscall.c`): session create, resource map/acquire,
  IRQ subscribe, event wait/poll, DMA broker ops.
- `axdrivers/examples/virtio/` (or a synthetic "virtual device") — a
  test userspace driver for a virtual device.

Modified files:

- `kernel/syscall.c` `sys_ioctl()` is replaced by a generic per-node
  dispatcher (the current "everything else goes to the DRM dispatcher"
  hack is removed); each device node exposes its own operations.

Exit criteria:

- A userspace driver process runs for a virtual device, receives events,
  and uses capability handles (no kernel pointers, no kmalloc).

### Phase 5 — axdriverd

**Goal:** userspace service manager: discovery, manifest matching, driver
packages, crash recovery.

New files:

- `axdrivers/userspace/axdriverd/` — manifest parser/validator
  (`manifest.toml`: name, version, abi, domain, [match], [permissions]),
  package store `/System/Drivers/<name>/` with `manifest.toml` + `driver.elf`.
- Tools: `axdrv-pack` (build a driver package), `axdrv-inspect`
  (dump ABI/ids/ops of an ELF), `axdrv-build`, `axdrv-test`.
- Root manifest (`root_manifest.txt`) gains `System/Drivers/...` entries.

Modified files:

- Permission validation reuses `sec_check_cap()` with
  `CAP_DRIVER`, `CAP_RESOURCE`, `CAP_SERVICE_MGMT`; manifest permissions are
  checked, not trusted.
- `userspace/init.c` starts axdriverd (optional; boot-critical drivers must
  not depend on it).

Exit criteria:

- axdriverd discovers a package, matches it by manifest, spawns the driver
  process, restarts a crashed one; logs to the journal.

### Phase 6 — Driver Classes

**Goal:** one interface per device class; OS services consume the class
interfaces instead of driver internals.

New files:

- `axdrivers/kernel/classes/{gfx,net,hid,block,audio,serial}` and
  `axdrivers/include/axdrivers/{gfx.h,net.h,input.h,block.h,serial.h}`.
- Class interfaces: probe/bind/get events/read/write/... as appropriate.

Modified files:

- Consumers (Network Stack, axwm/Aluminium, input subsystem, axiomefs/VFS,
  TTY, audio server) switch to class APIs; direct dependencies on kernel
  driver structs are removed.
- `/Devices` and devfs keep working (compat layer).

Exit criteria:

- A driver for any class is usable by the corresponding OS service without
  knowing the kernel driver struct.

### Phase 7 — Isolation

**Goal:** IOMMU, DMA isolation, interrupt remapping, strict capability
grants.

New files:

- IOMMU core (MMIO region isolation, `iommu_map/unmap`, interrupt
  remapping support).
- DMA isolation in the resource manager and in the userspace broker
  (restricted DMA buffers only).
- Interrupt remapping: route device IRQs to vectors chosen by the driver.

Modified files:

- Capability checks in all userspace resource syscalls
  (`CAP_RESOURCE`, `CAP_DRIVER` grants per session/device).
- Manifest permissions are enforced at grant time.

Exit criteria:

- A userspace driver cannot map a BAR it was not granted, cannot receive
  IRQs outside its grant, and DMA buffers are restricted.

---

## 6. Cross-cutting rules

- **ABI versioning:** a driver built with SDK v1 must run on a compatible
  kernel v1.x. The ABI header is checked at load; unknown ops/fields are
  ignored (forward compatible), ABI mismatch is an error.
- **Languages:** C11 for kernel, libc and userland. C++17 (freestanding,
  no exceptions/RTTI/libstdc++) is allowed only in the HAL and in
  `axdrivers/kernel/resource` code that touches HAL, via the C shims or
  C++ shims.
- **Naming:** snake_case functions/variables, SCREAMING_SNAKE macros,
  `g_` globals, `_t` typedefs, 4-space indent, K&R braces, 100-column lines
  (see `docs/conventions.md`).
- **Build:** kernel build picks up `axdrivers/kernel/**/*.c`; top-level
  Makefile unchanged except for new bin/manifest entries.
- **Tests:** host unit tests for matching/lifecycle/ABI live in `tests/`
  (run with `make test`, HOSTCC); kernel boot tests via QEMU serial.
- **Docs:** `axdrivers/docs/` (architecture.md, kernel-drivers.md,
  userspace-drivers.md, resource-management.md, abi.md).

## 7. Invariants

1. `module` is never treated as a driver; driver registration is explicit.
2. `remove()` of every device owned by a driver runs before the module
   (or driver) is unloaded/freed.
3. Userspace code never sees kernel pointers, `kmalloc()`, or raw IRQ
   handler registration.
4. Userspace-domain IRQ handlers never run in interrupt context.
5. Legacy `struct device`, `/Devices` and the old registry API keep
   working throughout Phase 1.
6. Boot-critical drivers (interrupt controllers, timer, boot storage,
   memory controllers, PCI host bridge, USB host controller initially,
   NVMe/SATA, e1000 as .kxt) are available without axdriverd.
7. The kernel keeps the policy for resource grants.
