#include "broker.h"
#include <axdrivers/device.h>
#include "../core/axdrv_core.h"
#include "spinlock.h"
#include "slab.h"
#include "security.h"
#include "sched.h"
#include "string.h"
#include "pci.h"
#include "vmm.h"
#include "iommu.h"
#include <axdrivers/dma.h>
#include "hal/cshim.h"

#define AXDRV_SESSION_HANDLE_BASE 0x4158445200000000ULL

struct axdrv_resource;
#define AXDRV_SESSION_EVENT_CAPACITY 32u
#define AXDRV_SESSION_LIMIT 32u
#define AXDRV_MMIO_MAX_PAGES 4096u
#define AXDRV_IRQ_LINES 16u
#define AXDRV_IRQ_VECTOR_BASE 0x50u

struct axdrv_mmio_mapping {
    struct mmu_root *root;
    uint64_t virt;
    uint64_t phys;
    uint64_t pages;
    struct axdrv_mmio_mapping *next;
};

/* Session DMA mapping: kernel-allocated frames are mapped into an
   explicit user VA with MMU_SHARED; the session/device owns the
   mapping and the frames until the session closes or the DMA is
   freed. */
struct axdrv_dma_mapping {
    struct mmu_root *root;
    uint64_t virt;
    uint64_t phys_base;
    uint64_t pages;
    struct axdrv_resource *resource;
    struct axdrv_dma_mapping *next;
};

struct axdrv_session {
    uint64_t handle;
    int owner_pid;
    struct axdrv_device *device;
    struct thread *waiter;
    struct axdrv_event events[AXDRV_SESSION_EVENT_CAPACITY];
    uint32_t event_head;
    uint32_t event_count;
    uint32_t waiters;
    int closed;
    int detached;
    int free_on_close;
    struct thread *pending_wake;
    struct axdrv_mmio_mapping *mappings;
    struct axdrv_dma_mapping *dma_mappings;
    int irq_line;
    int irq_pending;
    struct axdrv_session *next;
};

static spinlock_t s_session_lock = SPINLOCK_INIT;
static struct axdrv_session *s_sessions;
static uint64_t s_next_handle = AXDRV_SESSION_HANDLE_BASE;
static uint32_t s_session_count;
static uint32_t s_irq_subscribers[AXDRV_IRQ_LINES];

static void broker_irq_handler(void *ctx, void *frame)
{
    (void)frame;
    unsigned int irq = (unsigned int)(uintptr_t)ctx;
    axdrv_session_irq_dispatch(irq);
    hal_irq_eoi();
}

static int irq_line_supported(unsigned int irq)
{
    /* Legacy system lines owned by the kernel's timer, PS/2, RTC and UART
       paths are not brokerable. PCI devices conventionally use 3-7, 9-11,
       or 14-15. */
    return irq < AXDRV_IRQ_LINES && irq != 0 && irq != 1 && irq != 2 &&
           irq != 4 && irq != 8 && irq != 12;
}

static int session_irq_release_locked(struct axdrv_session *s)
{
    if (s->irq_line < 0 || (unsigned int)s->irq_line >= AXDRV_IRQ_LINES)
        return 0;
    unsigned int irq = (unsigned int)s->irq_line;
    s->irq_line = -1;
    if (!s_irq_subscribers[irq] || --s_irq_subscribers[irq] != 0)
        return 0;
    uint8_t vector = (uint8_t)(AXDRV_IRQ_VECTOR_BASE + irq);
    hal_irq_mask((int)irq, 1);
    (void)hal_irq_unregister(vector);
    s->irq_pending = 0;
    return 0;
}

static void mmio_mapping_revoke(struct axdrv_mmio_mapping *m)
{
    for (uint64_t i = 0; i < m->pages; i++)
    {
        uint64_t va = m->virt + i * PAGE_SIZE;
        uint64_t entry = vmm_virt_entry_in(m->root, va);
        /* munmap() may already have removed this grant and reused its VA.
           Never revoke a replacement mapping owned by the process. */
        if ((entry & 1ULL) && (entry & (1ULL << 9)) &&
            vmm_virt_to_phys_in(m->root, va) == m->phys + i * PAGE_SIZE)
            (void)vmm_unmap_page_in(m->root, va);
    }
}

static void session_revoke_mappings_locked(struct axdrv_session *s)
{
    struct axdrv_mmio_mapping *m = s->mappings;
    s->mappings = 0;
    while (m)
    {
        struct axdrv_mmio_mapping *next = m->next;
        mmio_mapping_revoke(m);
        kfree(m);
        m = next;
    }
}

static void dma_mapping_revoke(struct axdrv_dma_mapping *m)
{
    for (uint64_t i = 0; i < m->pages; i++)
    {
        uint64_t va = m->virt + i * PAGE_SIZE;
        uint64_t entry = vmm_virt_entry_in(m->root, va);
        /* munmap() may already have removed this grant and reused
           its VA. Never revoke a replacement mapping owned by the
           process. */
        if ((entry & 1ULL) && (entry & (1ULL << 9)) &&
            vmm_virt_to_phys_in(m->root, va) ==
                m->phys_base + i * PAGE_SIZE)
            (void)vmm_unmap_page_in(m->root, va);
    }
    /* The frames belong to the DMA resource; release them once the
       user VA mapping is gone. */
    if (m->resource && m->resource->state == AXDRV_RESOURCE_IN_USE)
        axdrv_dma_release(m->resource);
    m->resource = 0;
}

static void session_revoke_dma_mappings_locked(struct axdrv_session *s)
{
    struct axdrv_dma_mapping *m = s->dma_mappings;
    s->dma_mappings = 0;
    while (m)
    {
        struct axdrv_dma_mapping *next = m->next;
        dma_mapping_revoke(m);
        kfree(m);
        m = next;
    }
}

static struct axdrv_session *session_find_locked(int pid, uint64_t handle)
{
    for (struct axdrv_session *s = s_sessions; s; s = s->next)
        if (s->owner_pid == pid && s->handle == handle)
            return s;
    return 0;
}

int axdrv_session_open(int pid, uint64_t device_id, uint64_t *handle)
{
    if (pid <= 0 || !device_id || !handle)
        return -EINVAL;

    struct axdrv_session *session =
        (struct axdrv_session *)kmalloc(sizeof(*session));
    if (!session)
        return -ENOMEM;
    memset(session, 0, sizeof(*session));

    unsigned long flags = spin_lock_irq(&s_session_lock);
    /* Device teardown takes this same lock before unlinking/freeing the
       object, so lookup and ownership acquisition must be one critical
       section. */
    struct axdrv_device *dev = axdrv_device_find_by_id(device_id);
    if (!dev)
    {
        spin_unlock_irq(&s_session_lock, flags);
        kfree(session);
        return -ENODEV;
    }
    if (s_session_count >= AXDRV_SESSION_LIMIT)
    {
        spin_unlock_irq(&s_session_lock, flags);
        kfree(session);
        return -ENOSPC;
    }
    if (dev->driver || dev->state != AXDRV_STATE_DISCOVERED ||
        __sync_val_compare_and_swap(&dev->userspace_owner_pid, 0, pid) != 0)
    {
        spin_unlock_irq(&s_session_lock, flags);
        kfree(session);
        return -EBUSY;
    }

    uint64_t next = ++s_next_handle;
    if (next == 0)
        next = ++s_next_handle;
    session->handle = next;
    session->owner_pid = pid;
    session->device = dev;
    session->irq_line = -1;
    session->next = s_sessions;
    s_sessions = session;
    s_session_count++;
    *handle = session->handle;
    spin_unlock_irq(&s_session_lock, flags);
    return 0;
}

static int session_close_locked(int pid, uint64_t handle,
                                struct axdrv_session **released,
                                struct thread **wake)
{
    struct axdrv_session **link = &s_sessions;
    while (*link)
    {
        struct axdrv_session *s = *link;
        if (s->owner_pid == pid && s->handle == handle)
        {
            *link = s->next;
            session_revoke_mappings_locked(s);
            session_revoke_dma_mappings_locked(s);
            (void)session_irq_release_locked(s);
            if (s->device)
                (void)__sync_bool_compare_and_swap(
                    &s->device->userspace_owner_pid, pid, 0);
            s->device = 0;
            s->closed = 1;
            s->detached = 1;
            *wake = s->waiter;
            s->waiter = 0;
            s->pending_wake = *wake;
            s->free_on_close = (s->waiters == 0);
            s_session_count--;
            s->next = 0;
            *released = s;
            return 0;
        }
        link = &s->next;
    }
    return -EBADF;
}

int axdrv_session_close(int pid, uint64_t handle)
{
    if (pid <= 0 || handle < AXDRV_SESSION_HANDLE_BASE)
        return -EBADF;

    struct axdrv_session *released = 0;
    struct thread *wake = 0;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    int rc = session_close_locked(pid, handle, &released, &wake);
    int free_now = released && released->free_on_close;
    spin_unlock_irq(&s_session_lock, flags);
    if (wake)
        sched_wake(wake);
    if (free_now)
        kfree(released);
    return rc;
}

void axdrv_session_close_all(int pid)
{
    if (pid <= 0)
        return;

    struct axdrv_session *released = 0;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    struct axdrv_session **link = &s_sessions;
    while (*link)
    {
        struct axdrv_session *s = *link;
        if (s->owner_pid != pid)
        {
            link = &s->next;
            continue;
        }
        *link = s->next;
        session_revoke_mappings_locked(s);
        session_revoke_dma_mappings_locked(s);
        (void)session_irq_release_locked(s);
        if (s->device)
            (void)__sync_bool_compare_and_swap(
                &s->device->userspace_owner_pid, pid, 0);
        s->device = 0;
        s->closed = 1;
        s->detached = 1;
        s->pending_wake = s->waiter;
        s->waiter = 0;
        s->free_on_close = (s->waiters == 0);
        s_session_count--;
        s->next = released;
        released = s;
    }
    spin_unlock_irq(&s_session_lock, flags);

    while (released)
    {
        struct axdrv_session *next = released->next;
        struct thread *wake = released->pending_wake;
        int free_now = released->free_on_close;
        if (wake)
            sched_wake(wake);
        if (free_now)
            kfree(released);
        released = next;
    }
}

int axdrv_session_event_wait(int pid, uint64_t handle,
                             struct axdrv_event *event)
{
    struct thread *self = sched_current();
    if (!self || pid <= 0 || !event)
        return -EINVAL;

    struct axdrv_session *session = 0;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    session = session_find_locked(pid, handle);
    if (!session)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EBADF;
    }
    if (session->waiter && session->waiter != self)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EBUSY;
    }
    session->waiters++;

    int rc = 0;
    for (;;)
    {
        if (session->event_count)
        {
            *event = session->events[session->event_head];
            session->event_head =
                (session->event_head + 1) % AXDRV_SESSION_EVENT_CAPACITY;
            session->event_count--;
            break;
        }
        if (session->closed || !session->device)
        {
            rc = -ENODEV;
            break;
        }
        if (__atomic_load_n(&self->sig_pending, __ATOMIC_ACQUIRE) &
            ~self->sig_mask)
        {
            rc = -EINTR;
            break;
        }

        session->waiter = self;
        self->blocked_on = "axdrv-event";
        sched_prepare_block();
        spin_unlock_irq(&s_session_lock, flags);
        sched_suspend_preblocked();

        flags = spin_lock_irq(&s_session_lock);
        if (session->waiter == self)
            session->waiter = 0;
    }

    session->waiters--;
    int free_session = session->detached && session->waiters == 0;
    spin_unlock_irq(&s_session_lock, flags);
    if (free_session)
        kfree(session);
    return rc;
}

int axdrv_session_event_post(struct axdrv_device *dev,
                             const struct axdrv_event *event)
{
    if (!dev || !event || event->size > sizeof(event->data))
        return -EINVAL;

    struct thread *wake = 0;
    int rc = -ENOENT;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    for (struct axdrv_session *s = s_sessions; s; s = s->next)
    {
        if (s->device != dev || s->closed)
            continue;
        if (s->event_count == AXDRV_SESSION_EVENT_CAPACITY)
        {
            rc = -ENOSPC;
            break;
        }
        uint32_t tail =
            (s->event_head + s->event_count) % AXDRV_SESSION_EVENT_CAPACITY;
        s->events[tail] = *event;
        s->event_count++;
        wake = s->waiter;
        s->waiter = 0;
        rc = 0;
        break;
    }
    spin_unlock_irq(&s_session_lock, flags);
    if (wake)
        sched_wake(wake);
    return rc;
}

static int mmio_range_valid(uint64_t virt, uint64_t length)
{
    const uint64_t user_max = 0x0000800000000000ULL;
    if (!length || (virt & (PAGE_SIZE - 1)) ||
        (length & (PAGE_SIZE - 1)) || virt < USERSPACE_BASE ||
        virt >= user_max || length > user_max - virt)
        return 0;
    return 1;
}

int axdrv_session_mmio_map(int pid, uint64_t handle, unsigned int bar,
                           uint64_t offset, uint64_t length, uint64_t virt)
{
    if (pid <= 0 || bar >= 6 || (offset & (PAGE_SIZE - 1)) ||
        !mmio_range_valid(virt, length) ||
        length / PAGE_SIZE > AXDRV_MMIO_MAX_PAGES)
        return -EINVAL;

    struct axdrv_mmio_mapping *mapping =
        (struct axdrv_mmio_mapping *)kmalloc(sizeof(*mapping));
    if (!mapping)
        return -ENOMEM;
    memset(mapping, 0, sizeof(*mapping));

    unsigned long flags = spin_lock_irq(&s_session_lock);
    struct axdrv_session *s = session_find_locked(pid, handle);
    struct thread *t = sched_current();
    if (!s)
    {
        spin_unlock_irq(&s_session_lock, flags);
        kfree(mapping);
        return -EBADF;
    }
    if (!t || !t->mmu || s->closed || !s->device ||
        s->owner_pid != pid || s->device->bus != AXDRV_BUS_PCI ||
        !s->device->bus_device)
    {
        spin_unlock_irq(&s_session_lock, flags);
        kfree(mapping);
        return -ENODEV;
    }

    struct pci_device *pdev = (struct pci_device *)s->device->bus_device;
    if (!pci_bar_is_mmio(pdev, (int)bar))
    {
        spin_unlock_irq(&s_session_lock, flags);
        kfree(mapping);
        return -EINVAL;
    }
    uint64_t phys = pci_bar_addr(pdev, (int)bar);
    uint64_t size = pci_bar_size(pdev, (int)bar);
    if (!phys || !size || offset > size || length > size - offset ||
        phys > UINT64_MAX - offset || ((phys + offset) & (PAGE_SIZE - 1)))
    {
        spin_unlock_irq(&s_session_lock, flags);
        kfree(mapping);
        return -EINVAL;
    }

    uint64_t pages = length / PAGE_SIZE;
    for (uint64_t i = 0; i < pages; i++)
    {
        uint64_t va = virt + i * PAGE_SIZE;
        if (vmm_virt_entry_in(t->mmu, va) & 1ULL)
        {
            (void)vmm_unmap_range_in(t->mmu, virt, i);
            spin_unlock_irq(&s_session_lock, flags);
            kfree(mapping);
            return -EEXIST;
        }
        if (vmm_map_page_in(t->mmu, va, phys + offset + i * PAGE_SIZE,
                            MMU_USER | MMU_WRITE | MMU_NX | MMU_UNCACHED |
                            MMU_SHARED) < 0)
        {
            (void)vmm_unmap_range_in(t->mmu, virt, i);
            spin_unlock_irq(&s_session_lock, flags);
            kfree(mapping);
            return -ENOMEM;
        }
    }
    mapping->root = t->mmu;
    mapping->virt = virt;
    mapping->phys = phys + offset;
    mapping->pages = pages;
    mapping->next = s->mappings;
    s->mappings = mapping;
    spin_unlock_irq(&s_session_lock, flags);
    return 0;
}

int axdrv_session_mmio_unmap(int pid, uint64_t handle, uint64_t virt)
{
    if (pid <= 0)
        return -EBADF;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    struct axdrv_session *s = session_find_locked(pid, handle);
    if (!s)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EBADF;
    }
    struct axdrv_mmio_mapping **link = &s->mappings;
    while (*link && (*link)->virt != virt)
        link = &(*link)->next;
    if (!*link)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -ENOENT;
    }
    struct axdrv_mmio_mapping *m = *link;
    *link = m->next;
    mmio_mapping_revoke(m);
    spin_unlock_irq(&s_session_lock, flags);
    kfree(m);
    return 0;
}

/* ---- Session-scoped DMA ---- */

/* Brokered DMA: kernel-allocated frames for the session's device are
   mapped into an explicit user VA with MMU_SHARED. The session (or
   device teardown) owns the mapping and the frames; iovm returns the
   frame base (the device-visible address for now; a private AMD-Vi
   domain will assign the real IOVA). Fail closed unless the device
   has a verified isolated domain. */
int axdrv_session_dma_alloc(int pid, uint64_t handle, uint64_t pages,
                            uint64_t user_va, uint64_t *iovm)
{
    if (pid <= 0 || handle < AXDRV_SESSION_HANDLE_BASE)
        return -EBADF;
    if (!pages || !user_va || !iovm)
        return -EINVAL;

    unsigned long flags = spin_lock_irq(&s_session_lock);
    struct axdrv_session *s = session_find_locked(pid, handle);
    if (!s)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EBADF;
    }
    if (s->closed || !s->device)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -ENODEV;
    }
    /* Fail closed: the private AMD-Vi domain for the device must
       be created and verified (command completion) first. */
    if (!iommu_device_isolated(s->device) &&
        iommu_device_attach_isolated(s->device) != 0)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -ENODEV;
    }
    if (!iommu_device_isolated(s->device))
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -ENODEV;
    }
    if ((user_va & (PAGE_SIZE - 1)) ||
        user_va < USERSPACE_BASE ||
        user_va >= 0x0000800000000000ULL ||
        pages > (0x0000800000000000ULL - user_va) / PAGE_SIZE ||
        !mmio_range_valid(user_va, pages * PAGE_SIZE))
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EINVAL;
    }

    struct axdrv_device *device = s->device;
    struct axdrv_resource *r = axdrv_dma_alloc(device, pages);
    if (!r)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -ENOMEM;
    }
    struct thread *t = sched_current();
    if (!t || !t->mmu)
    {
        axdrv_dma_release(r);
        spin_unlock_irq(&s_session_lock, flags);
        return -ENODEV;
    }

    struct axdrv_dma_mapping *m =
        (struct axdrv_dma_mapping *)kmalloc(sizeof(*m));
    if (!m)
    {
        axdrv_dma_release(r);
        spin_unlock_irq(&s_session_lock, flags);
        return -ENOMEM;
    }
    memset(m, 0, sizeof(*m));
    m->root = t->mmu;
    m->virt = user_va;
    m->phys_base = (uint64_t)(uintptr_t)r->handle;
    m->pages = pages;
    m->resource = r;

    /* Map the frames into the device's private AMD-Vi domain and
       report the domain-assigned iova. */
    uint64_t iova = 0;
    if (iommu_domain_map_iova(device, m->phys_base,
                              m->pages * PAGE_SIZE, &iova) != 0)
    {
        axdrv_dma_release(r);
        kfree(m);
        spin_unlock_irq(&s_session_lock, flags);
        return -ENODEV;
    }

    int rc = 0;
    for (uint64_t i = 0; i < pages && rc == 0; i++)
    {
        uint64_t va = m->virt + i * PAGE_SIZE;
        if (vmm_virt_entry_in(t->mmu, va) & 1ULL)
        {
            rc = -EEXIST;
            break;
        }
        if (vmm_map_page_in(t->mmu, va, m->phys_base + i * PAGE_SIZE,
                            MMU_USER | MMU_WRITE | MMU_NX | MMU_UNCACHED |
                            MMU_SHARED) < 0)
            rc = -ENOMEM;
    }
    if (rc != 0)
    {
        for (uint64_t i = 0; i < pages; i++)
            (void)vmm_unmap_page_in(t->mmu,
                                    m->virt + i * PAGE_SIZE);
        axdrv_dma_release(r);
        kfree(m);
        spin_unlock_irq(&s_session_lock, flags);
        return rc;
    }

    m->next = s->dma_mappings;
    s->dma_mappings = m;
    *iovm = iova;
    spin_unlock_irq(&s_session_lock, flags);
    return 0;
}

int axdrv_session_dma_free(int pid, uint64_t handle, uint64_t user_va)
{
    if (pid <= 0 || handle < AXDRV_SESSION_HANDLE_BASE || !user_va)
        return -EBADF;

    unsigned long flags = spin_lock_irq(&s_session_lock);
    struct axdrv_session *s = session_find_locked(pid, handle);
    if (!s)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EBADF;
    }
    struct axdrv_dma_mapping **link = &s->dma_mappings;
    while (*link && (*link)->virt != user_va)
        link = &(*link)->next;
    if (!*link)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -ENOENT;
    }
    struct axdrv_dma_mapping *m = *link;
    *link = m->next;
    for (uint64_t i = 0; i < m->pages; i++)
        (void)vmm_unmap_page_in(m->root, m->virt + i * PAGE_SIZE);
    if (m->resource && m->resource->state == AXDRV_RESOURCE_IN_USE)
        axdrv_dma_release(m->resource);
    m->resource = 0;
    /* Remove the frames from the device's private AMD-Vi domain. */
    if (s->device)
        (void)iommu_domain_unmap_iova(s->device, m->phys_base,
                                       m->pages * PAGE_SIZE);
    kfree(m);
    spin_unlock_irq(&s_session_lock, flags);
    return 0;
}

int axdrv_session_irq_subscribe(int pid, uint64_t handle)
{
    if (pid <= 0)
        return -EINVAL;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    struct axdrv_session *s = session_find_locked(pid, handle);
    if (!s)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EBADF;
    }
    if (s->closed || !s->device || s->device->bus != AXDRV_BUS_PCI ||
        !s->device->bus_device)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -ENODEV;
    }
    if (s->irq_line >= 0)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EEXIST;
    }

    struct pci_device *pdev = (struct pci_device *)s->device->bus_device;
    unsigned int irq = pdev->irq;
    if (!irq_line_supported(irq))
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -ENODEV;
    }
    /* Until the broker can coordinate acknowledgements across shared INTx
       lines, keep each routed line exclusive. */
    if (s_irq_subscribers[irq] != 0)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EBUSY;
    }
    if (s_irq_subscribers[irq] == 0)
    {
        uint8_t vector = (uint8_t)(AXDRV_IRQ_VECTOR_BASE + irq);
        if (hal_irq_register(vector, broker_irq_handler,
                             (void *)(uintptr_t)irq) != 0)
        {
            spin_unlock_irq(&s_session_lock, flags);
            return -EBUSY;
        }
        /* Route only after publishing the handler. */
        hal_irq_route((int)irq, vector, 0);
    }
    s_irq_subscribers[irq]++;
    s->irq_line = (int)irq;
    spin_unlock_irq(&s_session_lock, flags);
    return 0;
}

int axdrv_session_irq_unsubscribe(int pid, uint64_t handle)
{
    if (pid <= 0)
        return -EINVAL;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    struct axdrv_session *s = session_find_locked(pid, handle);
    if (!s)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EBADF;
    }
    if (s->irq_line < 0)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -ENOENT;
    }
    (void)session_irq_release_locked(s);
    spin_unlock_irq(&s_session_lock, flags);
    return 0;
}

int axdrv_session_irq_ack(int pid, uint64_t handle)
{
    if (pid <= 0)
        return -EINVAL;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    struct axdrv_session *s = session_find_locked(pid, handle);
    if (!s)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EBADF;
    }
    if (s->irq_line < 0 || !s->irq_pending)
    {
        spin_unlock_irq(&s_session_lock, flags);
        return -EAGAIN;
    }
    s->irq_pending = 0;
    hal_irq_mask(s->irq_line, 0);
    spin_unlock_irq(&s_session_lock, flags);
    return 0;
}

void axdrv_session_irq_dispatch(unsigned int irq)
{
    if (irq >= AXDRV_IRQ_LINES)
        return;
    struct thread *wake[AXDRV_SESSION_LIMIT];
    size_t wake_count = 0;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    hal_irq_mask((int)irq, 1);
    for (struct axdrv_session *s = s_sessions; s; s = s->next)
    {
        if (s->closed || !s->device || s->irq_line != (int)irq)
            continue;
        s->irq_pending = 1;
        if (s->event_count == AXDRV_SESSION_EVENT_CAPACITY)
        {
            s->event_head =
                (s->event_head + 1) % AXDRV_SESSION_EVENT_CAPACITY;
            s->event_count--;
        }
        if (s->event_count < AXDRV_SESSION_EVENT_CAPACITY)
        {
            uint32_t tail =
                (s->event_head + s->event_count) % AXDRV_SESSION_EVENT_CAPACITY;
            memset(&s->events[tail], 0, sizeof(s->events[tail]));
            s->events[tail].type = AXDRV_EVENT_IRQ;
            s->events[tail].size = sizeof(uint64_t);
            s->events[tail].data[0] = irq;
            s->event_count++;
        }
        if (s->waiter && wake_count < AXDRV_SESSION_LIMIT)
        {
            wake[wake_count++] = s->waiter;
            s->waiter = 0;
        }
    }
    spin_unlock_irq(&s_session_lock, flags);
    for (size_t i = 0; i < wake_count; i++)
        sched_wake(wake[i]);
}

void axdrv_session_device_removed(struct axdrv_device *dev)
{
    if (!dev)
        return;
    struct thread *wake[AXDRV_SESSION_LIMIT];
    size_t wake_count = 0;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    for (struct axdrv_session *s = s_sessions; s; s = s->next)
    {
        if (s->device != dev)
            continue;
        session_revoke_mappings_locked(s);
        session_revoke_dma_mappings_locked(s);
        (void)session_irq_release_locked(s);
        if (s->event_count == AXDRV_SESSION_EVENT_CAPACITY)
        {
            s->event_head =
                (s->event_head + 1) % AXDRV_SESSION_EVENT_CAPACITY;
            s->event_count--;
        }
        uint32_t tail =
            (s->event_head + s->event_count) % AXDRV_SESSION_EVENT_CAPACITY;
        memset(&s->events[tail], 0, sizeof(s->events[tail]));
        s->events[tail].type = AXDRV_EVENT_DEVICE_REMOVED;
        s->event_count++;
        s->device = 0;
        s->closed = 1;
        if (s->waiter)
        {
            if (wake_count < AXDRV_SESSION_LIMIT)
                wake[wake_count++] = s->waiter;
            s->waiter = 0;
        }
    }
    __sync_lock_test_and_set(&dev->userspace_owner_pid, 0);
    spin_unlock_irq(&s_session_lock, flags);

    for (size_t i = 0; i < wake_count; i++)
        sched_wake(wake[i]);
}
