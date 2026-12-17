#include <axdrivers/user.h>
#include <stddef.h>

int axdrv_user_run(const struct axdrv_user_transport *transport,
                   const struct axdrv_user_driver_ops *ops,
                   void *driver_context, uint64_t device_id)
{
    if (!transport || !transport->open || !transport->wait ||
        !transport->close || !ops || !ops->start || !ops->event ||
        !ops->stop)
        return -1;

    int rc = transport->open(transport->context, device_id);
    if (rc < 0)
        return rc;

    int started = 0;
    rc = ops->start(driver_context, device_id);
    if (rc >= 0)
    {
        started = 1;
        for (;;)
        {
            struct axdrv_event event = {0};
            rc = transport->wait(transport->context, &event,
                                 AXDRV_USER_WAIT_FOREVER);
            if (rc < 0)
                break;
            if (event.size > sizeof(event.data))
            {
                rc = -1;
                break;
            }
            if (event.type == AXDRV_EVENT_DEVICE_REMOVED)
            {
                rc = 0;
                break;
            }
            rc = ops->event(driver_context, &event);
            if (rc < 0)
                break;
        }
    }

    if (started)
        ops->stop(driver_context);
    transport->close(transport->context);
    return rc;
}
