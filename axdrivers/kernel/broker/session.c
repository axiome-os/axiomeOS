#include "broker.h"
#include <axdrivers/device.h>
#include "../core/axdrv_core.h"
#include "spinlock.h"
#include "slab.h"
#include "security.h"
#include "string.h"

#define AXDRV_SESSION_HANDLE_BASE 0x4158445200000000ULL

struct axdrv_session {
    uint64_t handle;
    int owner_pid;
    struct axdrv_device *device;
    struct axdrv_session *next;
};

static spinlock_t s_session_lock = SPINLOCK_INIT;
static struct axdrv_session *s_sessions;
static uint64_t s_next_handle = AXDRV_SESSION_HANDLE_BASE;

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
    session->next = s_sessions;
    s_sessions = session;
    *handle = session->handle;
    spin_unlock_irq(&s_session_lock, flags);
    return 0;
}

static int session_close_locked(int pid, uint64_t handle,
                                struct axdrv_session **released)
{
    struct axdrv_session **link = &s_sessions;
    while (*link)
    {
        struct axdrv_session *s = *link;
        if (s->owner_pid == pid && s->handle == handle)
        {
            *link = s->next;
            if (s->device)
                (void)__sync_bool_compare_and_swap(
                    &s->device->userspace_owner_pid, pid, 0);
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
    unsigned long flags = spin_lock_irq(&s_session_lock);
    int rc = session_close_locked(pid, handle, &released);
    spin_unlock_irq(&s_session_lock, flags);
    if (released)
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
        if (s->device)
            (void)__sync_bool_compare_and_swap(
                &s->device->userspace_owner_pid, pid, 0);
        s->next = released;
        released = s;
    }
    spin_unlock_irq(&s_session_lock, flags);

    while (released)
    {
        struct axdrv_session *next = released->next;
        kfree(released);
        released = next;
    }
}

void axdrv_session_device_removed(struct axdrv_device *dev)
{
    if (!dev)
        return;
    struct axdrv_session *released = 0;
    unsigned long flags = spin_lock_irq(&s_session_lock);
    struct axdrv_session **link = &s_sessions;
    while (*link)
    {
        struct axdrv_session *s = *link;
        if (s->device != dev)
        {
            link = &s->next;
            continue;
        }
        *link = s->next;
        s->next = released;
        released = s;
    }
    __sync_lock_test_and_set(&dev->userspace_owner_pid, 0);
    spin_unlock_irq(&s_session_lock, flags);

    while (released)
    {
        struct axdrv_session *next = released->next;
        kfree(released);
        released = next;
    }
}
