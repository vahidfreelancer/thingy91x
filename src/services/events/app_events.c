#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include "app_events.h"

LOG_MODULE_REGISTER(app_events_service);

/*
 * Static fixed-size memory slab overriding app_event_manager's default k_malloc()
 * to guarantee zero post-boot dynamic heap fragmentation per GEMINI.md policy.
 */
#define APP_EVENT_SLAB_BLOCK_SIZE  64
#define APP_EVENT_SLAB_BLOCK_COUNT 16

K_MEM_SLAB_DEFINE_STATIC(app_event_slab, APP_EVENT_SLAB_BLOCK_SIZE, APP_EVENT_SLAB_BLOCK_COUNT, 4);

static bool event_bus_initialized = false;

void *app_event_manager_alloc(size_t size)
{
    if (size > APP_EVENT_SLAB_BLOCK_SIZE) {
        LOG_ERR("Requested event size %u exceeds static slab block size %u",
                (unsigned int)size, APP_EVENT_SLAB_BLOCK_SIZE);
        return NULL;
    }

    void *block = NULL;
    if (k_mem_slab_alloc(&app_event_slab, &block, K_NO_WAIT) != 0) {
        LOG_ERR("Static event slab exhausted (%u blocks in flight)", APP_EVENT_SLAB_BLOCK_COUNT);
        return NULL;
    }

    return block;
}

void app_event_manager_free(void *addr)
{
    if (addr != NULL) {
        k_mem_slab_free(&app_event_slab, addr);
    }
}

static void log_app_button_event(const struct app_event_header *aeh)
{
    const struct app_button_event *ev = cast_app_button_event(aeh);
    APP_EVENT_MANAGER_LOG(aeh, "button=%u action=%d", ev->button_id + 1U, (int)ev->action);
}

APP_EVENT_TYPE_DEFINE(app_button_event,
                      log_app_button_event,
                      NULL,
                      APP_EVENT_FLAGS_CREATE(APP_EVENT_TYPE_FLAGS_INIT_LOG_ENABLE));

static void log_app_sensor_alert_event(const struct app_event_header *aeh)
{
    const struct app_sensor_alert_event *ev = cast_app_sensor_alert_event(aeh);
    APP_EVENT_MANAGER_LOG(aeh, "alert_type=%d value=%.2f", (int)ev->type, (double)ev->value);
}

APP_EVENT_TYPE_DEFINE(app_sensor_alert_event,
                      log_app_sensor_alert_event,
                      NULL,
                      APP_EVENT_FLAGS_CREATE(APP_EVENT_TYPE_FLAGS_INIT_LOG_ENABLE));

static void log_app_network_event(const struct app_event_header *aeh)
{
    const struct app_network_event *ev = cast_app_network_event(aeh);
    APP_EVENT_MANAGER_LOG(aeh, "net_state=%d detail=%d", (int)ev->state, (int)ev->detail);
}

APP_EVENT_TYPE_DEFINE(app_network_event,
                      log_app_network_event,
                      NULL,
                      APP_EVENT_FLAGS_CREATE());

int app_events_init(void)
{
    if (event_bus_initialized) {
        return 0;
    }

    int err = app_event_manager_init();
    if (err != 0) {
        LOG_ERR("Failed to initialize Application Event Manager (err: %d)", err);
        return err;
    }

    event_bus_initialized = true;
    LOG_INF("Application Event Manager initialized (static slab: %u x %u B)",
            APP_EVENT_SLAB_BLOCK_COUNT, APP_EVENT_SLAB_BLOCK_SIZE);
    return 0;
}

int app_events_publish_button(uint8_t button_id, enum app_button_action action)
{
    if (!event_bus_initialized) {
        return -EAGAIN;
    }

    struct app_button_event *ev = new_app_button_event();
    if (!ev) {
        return -ENOMEM;
    }

    ev->button_id = button_id;
    ev->action = action;
    APP_EVENT_SUBMIT(ev);
    return 0;
}

int app_events_publish_sensor_alert(enum app_sensor_alert_type type, float value)
{
    if (!event_bus_initialized) {
        return -EAGAIN;
    }

    struct app_sensor_alert_event *ev = new_app_sensor_alert_event();
    if (!ev) {
        return -ENOMEM;
    }

    ev->type = type;
    ev->value = value;
    APP_EVENT_SUBMIT(ev);
    return 0;
}

int app_events_publish_network(enum app_network_state state, int32_t detail)
{
    if (!event_bus_initialized) {
        return -EAGAIN;
    }

    struct app_network_event *ev = new_app_network_event();
    if (!ev) {
        return -ENOMEM;
    }

    ev->state = state;
    ev->detail = detail;
    APP_EVENT_SUBMIT(ev);
    return 0;
}
