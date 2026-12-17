#include <axdrivers/user.h>
#include <stdio.h>
#include <string.h>

struct fake_transport {
    unsigned int open_count;
    unsigned int close_count;
    unsigned int wait_count;
    unsigned int next_event;
    int fail_open;
    int fail_wait;
    struct axdrv_event events[3];
};

struct fake_driver {
    unsigned int start_count;
    unsigned int event_count;
    unsigned int stop_count;
    int fail_start;
    int fail_event;
    uint64_t device_id;
};

static int fake_open(void *context, uint64_t device_id)
{
    struct fake_transport *transport = context;
    (void)device_id;
    transport->open_count++;
    return transport->fail_open ? -7 : 0;
}

static int fake_wait(void *context, struct axdrv_event *event,
                     uint32_t timeout_ms)
{
    struct fake_transport *transport = context;
    transport->wait_count++;
    if (timeout_ms != AXDRV_USER_WAIT_FOREVER)
        return -1;
    if (transport->fail_wait)
        return -8;
    if (transport->next_event >= 3)
        return -1;
    *event = transport->events[transport->next_event++];
    return 0;
}

static void fake_close(void *context)
{
    struct fake_transport *transport = context;
    transport->close_count++;
}

static int fake_start(void *context, uint64_t device_id)
{
    struct fake_driver *driver = context;
    driver->start_count++;
    driver->device_id = device_id;
    return driver->fail_start ? -9 : 0;
}

static int fake_event(void *context, const struct axdrv_event *event)
{
    struct fake_driver *driver = context;
    driver->event_count++;
    if (event->type != AXDRV_EVENT_USER_BASE ||
        event->size != sizeof(uint64_t) ||
        event->data[0] != 0x1234)
        return -1;
    return driver->fail_event ? -10 : 0;
}

static void fake_stop(void *context)
{
    struct fake_driver *driver = context;
    driver->stop_count++;
}

static void init_fake(struct fake_transport *transport)
{
    memset(transport, 0, sizeof(*transport));
    transport->events[0].type = AXDRV_EVENT_USER_BASE;
    transport->events[0].size = sizeof(uint64_t);
    transport->events[0].data[0] = 0x1234;
    transport->events[1].type = AXDRV_EVENT_DEVICE_REMOVED;
}

int main(void)
{
    const struct axdrv_user_transport transport_ops = {
        .open = fake_open,
        .wait = fake_wait,
        .close = fake_close
    };
    const struct axdrv_user_driver_ops driver_ops = {
        .start = fake_start,
        .event = fake_event,
        .stop = fake_stop
    };
    struct fake_transport transport;
    struct fake_driver driver;

    init_fake(&transport);
    memset(&driver, 0, sizeof(driver));
    struct axdrv_user_transport transport_instance = transport_ops;
    transport_instance.context = &transport;

    int rc = axdrv_user_run(&transport_instance, &driver_ops, &driver, 0x55);
    if (rc != 0 || transport.open_count != 1 || transport.close_count != 1 ||
        transport.wait_count != 2 || driver.start_count != 1 ||
        driver.event_count != 1 || driver.stop_count != 1 ||
        driver.device_id != 0x55)
    {
        fprintf(stderr, "userspace driver lifecycle test failed\n");
        return 1;
    }

    init_fake(&transport);
    memset(&driver, 0, sizeof(driver));
    driver.fail_start = 1;
    transport_instance.context = &transport;
    rc = axdrv_user_run(&transport_instance, &driver_ops, &driver, 0x55);
    if (rc != -9 || transport.close_count != 1 || driver.stop_count != 0)
    {
        fprintf(stderr, "start-failure cleanup test failed\n");
        return 1;
    }

    init_fake(&transport);
    memset(&driver, 0, sizeof(driver));
    transport.fail_wait = 1;
    transport_instance.context = &transport;
    rc = axdrv_user_run(&transport_instance, &driver_ops, &driver, 0x55);
    if (rc != -8 || transport.close_count != 1 || driver.stop_count != 1)
    {
        fprintf(stderr, "wait-failure cleanup test failed\n");
        return 1;
    }

    puts("userspace driver lifecycle tests passed");
    return 0;
}
