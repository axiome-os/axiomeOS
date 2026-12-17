#include "broker.h"
#include <axdrivers/device.h>
#include "../core/axdrv_core.h"
#include "spinlock.h"
#include "slab.h"
#include "security.h"
#include "sched.h"
#include "string.h"

#define AXDRV_SESSION_HANDLE_BASE 0x4158445200000000ULL
#define AXDRV_SESSION_EVENT_CAPACITY 32u
#define AXDRV_SESSION_LIMIT 32u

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
    struct axdrv_session *next;
};

static spinlock_t s_session_lock = SPINLOCK_INIT;
static struct axdrv_session *s_sessions;
static uint64_t s_next_handle = AXDRV_SESSION_HANDLE_BASE;
static uint32_t s_session_count;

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
