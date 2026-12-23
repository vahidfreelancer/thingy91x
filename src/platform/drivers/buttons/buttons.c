#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include "buttons.h"

#if defined(CONFIG_APP_EVENT_BUS)
#include "app_events.h"
#endif

LOG_MODULE_REGISTER(buttons_driver);

#define BUTTON_DEBOUNCE_MS    30
#define BUTTON_LONG_PRESS_MS  1500

struct button_channel {
    enum button_id id;
    const struct gpio_dt_spec *spec;
    struct gpio_callback gpio_cb;
    struct k_work_delayable debounce_work;
    struct k_work_delayable long_press_work;
    bool stable_pressed;
    bool long_press_fired;
};

#if DT_NODE_HAS_STATUS(DT_NODELABEL(button0), okay)
static const struct gpio_dt_spec button0_spec = GPIO_DT_SPEC_GET(DT_NODELABEL(button0), gpios);
#endif

#if DT_NODE_HAS_STATUS(DT_NODELABEL(button1), okay)
static const struct gpio_dt_spec button1_spec = GPIO_DT_SPEC_GET(DT_NODELABEL(button1), gpios);
#endif

static struct button_channel channels[BUTTON_COUNT];
static button_event_cb_t registered_cb = NULL;

static void dispatch_button_event(enum button_id id, enum button_event event)
{
#if defined(CONFIG_APP_EVENT_BUS)
    enum app_button_action action = APP_BTN_ACTION_SINGLE_CLICK;
    switch (event) {
    case BUTTON_EVENT_SINGLE_CLICK: action = APP_BTN_ACTION_SINGLE_CLICK; break;
    case BUTTON_EVENT_DOUBLE_CLICK: action = APP_BTN_ACTION_DOUBLE_CLICK; break;
    case BUTTON_EVENT_LONG_PRESS:   action = APP_BTN_ACTION_LONG_PRESS;   break;
    case BUTTON_EVENT_RELEASED:     action = APP_BTN_ACTION_RELEASED;     break;
    }
    app_events_publish_button((uint8_t)id, action);
#endif

    if (registered_cb) {
        registered_cb(id, event);
    }
}

static void button_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(pins);

    struct button_channel *ch = CONTAINER_OF(cb, struct button_channel, gpio_cb);
    /* Defer debouncing and event dispatch out of ISR context into system workqueue */
    k_work_reschedule(&ch->debounce_work, K_MSEC(BUTTON_DEBOUNCE_MS));
}

static void button_long_press_handler(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct button_channel *ch = CONTAINER_OF(dwork, struct button_channel, long_press_work);

    if (ch->stable_pressed && !ch->long_press_fired) {
        ch->long_press_fired = true;
        LOG_INF("BUTTON%u held > %d ms (LONG_PRESS)", (unsigned int)ch->id + 1U, BUTTON_LONG_PRESS_MS);
        dispatch_button_event(ch->id, BUTTON_EVENT_LONG_PRESS);
    }
}

static void button_debounce_handler(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct button_channel *ch = CONTAINER_OF(dwork, struct button_channel, debounce_work);

    if (!ch->spec || !gpio_is_ready_dt(ch->spec)) {
        return;
    }

    int raw = gpio_pin_get_dt(ch->spec);
    if (raw < 0) {
        return;
    }

    bool pressed_now = (raw > 0);
    if (pressed_now == ch->stable_pressed) {
        return;
    }

    ch->stable_pressed = pressed_now;

    if (pressed_now) {
        ch->long_press_fired = false;
        LOG_INF("[BUTTON%u] Pressed (%s pin %u)",
                (unsigned int)ch->id + 1U, ch->spec->port->name, ch->spec->pin);
        dispatch_button_event(ch->id, BUTTON_EVENT_SINGLE_CLICK);
        k_work_reschedule(&ch->long_press_work, K_MSEC(BUTTON_LONG_PRESS_MS));
    } else {
        k_work_cancel_delayable(&ch->long_press_work);
        LOG_DBG("[BUTTON%u] Released", (unsigned int)ch->id + 1U);
#if defined(CONFIG_APP_EVENT_BUS)
        app_events_publish_button((uint8_t)ch->id, APP_BTN_ACTION_RELEASED);
#endif
    }
}

static int init_single_button(struct button_channel *ch, enum button_id id,
                              const struct gpio_dt_spec *spec)
{
    ch->id = id;
    ch->spec = spec;
    ch->stable_pressed = false;
    ch->long_press_fired = false;

    k_work_init_delayable(&ch->debounce_work, button_debounce_handler);
    k_work_init_delayable(&ch->long_press_work, button_long_press_handler);

    if (!spec) {
        return 0;
    }

    if (!gpio_is_ready_dt(spec)) {
        LOG_ERR("GPIO controller for BUTTON%u is not ready", (unsigned int)id + 1U);
        return -ENODEV;
    }

    int err = gpio_pin_configure_dt(spec, GPIO_INPUT);
    if (err < 0) {
        LOG_ERR("Failed to configure BUTTON%u pin (err: %d)", (unsigned int)id + 1U, err);
        return err;
    }

    err = gpio_pin_interrupt_configure_dt(spec, GPIO_INT_EDGE_BOTH);
    if (err < 0) {
        LOG_ERR("Failed to configure BUTTON%u interrupt (err: %d)", (unsigned int)id + 1U, err);
        return err;
    }

    gpio_init_callback(&ch->gpio_cb, button_isr, BIT(spec->pin));
    err = gpio_add_callback(spec->port, &ch->gpio_cb);
    if (err < 0) {
        LOG_ERR("Failed to register BUTTON%u callback (err: %d)", (unsigned int)id + 1U, err);
        return err;
    }

    LOG_INF("BUTTON%u configured (%s pin %u, active-low debounced interrupt)",
            (unsigned int)id + 1U, spec->port->name, spec->pin);
    return 0;
}

int buttons_driver_init(void)
{
    registered_cb = NULL;

    const struct gpio_dt_spec *spec0 = NULL;
    const struct gpio_dt_spec *spec1 = NULL;

#if DT_NODE_HAS_STATUS(DT_NODELABEL(button0), okay)
    spec0 = &button0_spec;
#endif
#if DT_NODE_HAS_STATUS(DT_NODELABEL(button1), okay)
    spec1 = &button1_spec;
#endif

    int err = init_single_button(&channels[BUTTON_ID_1], BUTTON_ID_1, spec0);
    if (err < 0) {
        return err;
    }

    err = init_single_button(&channels[BUTTON_ID_2], BUTTON_ID_2, spec1);
    if (err < 0) {
        return err;
    }

    return 0;
}

int buttons_register_callback(button_event_cb_t callback)
{
    registered_cb = callback;
    return 0;
}

int buttons_read_state(enum button_id id, bool *is_pressed)
{
    if (id >= BUTTON_COUNT || !is_pressed) {
        return -EINVAL;
    }

    if (channels[id].spec && gpio_is_ready_dt(channels[id].spec)) {
        int raw = gpio_pin_get_dt(channels[id].spec);
        if (raw >= 0) {
            channels[id].stable_pressed = (raw > 0);
        }
    }

    *is_pressed = channels[id].stable_pressed;
    return 0;
}

int buttons_update(void)
{
    /* Debouncing and hold timing are handled asynchronously via k_work_delayable */
    return 0;
}
