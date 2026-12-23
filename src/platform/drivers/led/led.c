#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <math.h>
#include "led.h"

#if defined(CONFIG_PWM)
#include <zephyr/drivers/pwm.h>
#endif

LOG_MODULE_REGISTER(led_driver);

#define LED_ANIM_TICK_MS 100

#if defined(CONFIG_PWM) && \
    DT_NODE_HAS_STATUS(DT_NODELABEL(pwm_led0), okay) && \
    DT_NODE_HAS_STATUS(DT_NODELABEL(pwm_led1), okay) && \
    DT_NODE_HAS_STATUS(DT_NODELABEL(pwm_led2), okay)
#define USE_PWM_RGB_LEDS 1
static const struct pwm_dt_spec pwm_red   = PWM_DT_SPEC_GET(DT_NODELABEL(pwm_led0));
static const struct pwm_dt_spec pwm_green = PWM_DT_SPEC_GET(DT_NODELABEL(pwm_led1));
static const struct pwm_dt_spec pwm_blue  = PWM_DT_SPEC_GET(DT_NODELABEL(pwm_led2));
#else
#define USE_PWM_RGB_LEDS 0
#endif

#if DT_NODE_HAS_STATUS(DT_NODELABEL(red_led), okay)
static const struct gpio_dt_spec red_led_spec   = GPIO_DT_SPEC_GET(DT_NODELABEL(red_led), gpios);
#endif
#if DT_NODE_HAS_STATUS(DT_NODELABEL(green_led), okay)
static const struct gpio_dt_spec green_led_spec = GPIO_DT_SPEC_GET(DT_NODELABEL(green_led), gpios);
#endif
#if DT_NODE_HAS_STATUS(DT_NODELABEL(blue_led), okay)
static const struct gpio_dt_spec blue_led_spec  = GPIO_DT_SPEC_GET(DT_NODELABEL(blue_led), gpios);
#endif

static struct led_color current_color = {0, 0, 0};
static enum led_pattern current_pattern = LED_PATTERN_OFF;
static uint32_t anim_step = 0;
static bool use_pwm_backend = false;
static bool driver_ready = false;
static struct k_work_delayable led_anim_work;

static void apply_rgb_hardware(uint8_t r, uint8_t g, uint8_t b)
{
#if USE_PWM_RGB_LEDS
    if (use_pwm_backend) {
        uint32_t pulse_r = ((uint32_t)pwm_red.period * r) / 255U;
        uint32_t pulse_g = ((uint32_t)pwm_green.period * g) / 255U;
        uint32_t pulse_b = ((uint32_t)pwm_blue.period * b) / 255U;

        (void)pwm_set_pulse_dt(&pwm_red, pulse_r);
        (void)pwm_set_pulse_dt(&pwm_green, pulse_g);
        (void)pwm_set_pulse_dt(&pwm_blue, pulse_b);
        return;
    }
#endif

#if DT_NODE_HAS_STATUS(DT_NODELABEL(red_led), okay)
    if (gpio_is_ready_dt(&red_led_spec)) {
        (void)gpio_pin_set_dt(&red_led_spec, r > 127 ? 1 : 0);
    }
#endif
#if DT_NODE_HAS_STATUS(DT_NODELABEL(green_led), okay)
    if (gpio_is_ready_dt(&green_led_spec)) {
        (void)gpio_pin_set_dt(&green_led_spec, g > 127 ? 1 : 0);
    }
#endif
#if DT_NODE_HAS_STATUS(DT_NODELABEL(blue_led), okay)
    if (gpio_is_ready_dt(&blue_led_spec)) {
        (void)gpio_pin_set_dt(&blue_led_spec, b > 127 ? 1 : 0);
    }
#endif
}

static bool pattern_is_animated(enum led_pattern pattern)
{
    return (pattern != LED_PATTERN_OFF && pattern != LED_PATTERN_SOLID);
}

static void step_animation(void)
{
    anim_step++;

    if (current_pattern == LED_PATTERN_OFF) {
        apply_rgb_hardware(0, 0, 0);
        return;
    }

    uint8_t out_r = 0, out_g = 0, out_b = 0;

    switch (current_pattern) {
    case LED_PATTERN_SOLID:
        out_r = current_color.r;
        out_g = current_color.g;
        out_b = current_color.b;
        break;

    case LED_PATTERN_BLINK_SLOW:
        /* 1 Hz cycle at 100 ms tick (500 ms ON, 500 ms OFF) */
        if ((anim_step % 10U) < 5U) {
            out_r = current_color.r;
            out_g = current_color.g;
            out_b = current_color.b;
        }
        break;

    case LED_PATTERN_BLINK_FAST:
        /* ~5 Hz alert flash at 100 ms tick */
        if ((anim_step % 2U) == 0U) {
            out_r = current_color.r;
            out_g = current_color.g;
            out_b = current_color.b;
        }
        break;

    case LED_PATTERN_BREATHE: {
        /* Smooth ~3.1 s sinusoidal breathing envelope */
        float factor = (1.0f + sinf((float)anim_step * 0.2f)) * 0.5f;
        out_r = (uint8_t)((float)current_color.r * factor);
        out_g = (uint8_t)((float)current_color.g * factor);
        out_b = (uint8_t)((float)current_color.b * factor);
        break;
    }

    case LED_PATTERN_BOOT: {
        uint32_t phase = (anim_step / 3U) % 3U;
        if (phase == 0U)      { out_r = 255; out_g = 0;   out_b = 0;   }
        else if (phase == 1U) { out_r = 0;   out_g = 255; out_b = 0;   }
        else                  { out_r = 0;   out_g = 0;   out_b = 255; }
        break;
    }

    case LED_PATTERN_ERROR:
        if ((anim_step % 2U) == 0U) {
            out_r = 255;
            out_g = 0;
            out_b = 0;
        }
        break;

    default:
        break;
    }

    apply_rgb_hardware(out_r, out_g, out_b);
}

static void led_anim_work_handler(struct k_work *work)
{
    ARG_UNUSED(work);

    step_animation();

    if (pattern_is_animated(current_pattern)) {
        k_work_reschedule(&led_anim_work, K_MSEC(LED_ANIM_TICK_MS));
    }
}

int led_driver_init(void)
{
    k_work_init_delayable(&led_anim_work, led_anim_work_handler);

#if USE_PWM_RGB_LEDS
    if (pwm_is_ready_dt(&pwm_red) && pwm_is_ready_dt(&pwm_green) && pwm_is_ready_dt(&pwm_blue)) {
        use_pwm_backend = true;
        LOG_INF("RGB LED PWM driver initialized (8-bit smooth brightness & breathing).");
    }
#endif

    if (!use_pwm_backend) {
#if DT_NODE_HAS_STATUS(DT_NODELABEL(red_led), okay)
        if (gpio_is_ready_dt(&red_led_spec)) {
            gpio_pin_configure_dt(&red_led_spec, GPIO_OUTPUT_INACTIVE);
        }
#endif
#if DT_NODE_HAS_STATUS(DT_NODELABEL(green_led), okay)
        if (gpio_is_ready_dt(&green_led_spec)) {
            gpio_pin_configure_dt(&green_led_spec, GPIO_OUTPUT_INACTIVE);
        }
#endif
#if DT_NODE_HAS_STATUS(DT_NODELABEL(blue_led), okay)
        if (gpio_is_ready_dt(&blue_led_spec)) {
            gpio_pin_configure_dt(&blue_led_spec, GPIO_OUTPUT_INACTIVE);
        }
#endif
        LOG_INF("RGB LED GPIO fallback driver initialized.");
    }

    current_pattern = LED_PATTERN_OFF;
    current_color = (struct led_color){0, 0, 0};
    anim_step = 0;
    driver_ready = true;
    apply_rgb_hardware(0, 0, 0);

    return 0;
}

int led_set_color(uint8_t red, uint8_t green, uint8_t blue)
{
    return led_set_pattern(LED_PATTERN_SOLID, red, green, blue);
}

int led_set_pattern(enum led_pattern pattern, uint8_t red, uint8_t green, uint8_t blue)
{
    current_pattern = pattern;
    current_color = (struct led_color){red, green, blue};
    anim_step = 0;

    if (!driver_ready) {
        return 0;
    }

    if (pattern_is_animated(pattern)) {
        step_animation();
        k_work_reschedule(&led_anim_work, K_MSEC(LED_ANIM_TICK_MS));
    } else {
        /* Cancel periodic workqueue timer in OFF / SOLID states to allow deep idle sleep */
        k_work_cancel_delayable(&led_anim_work);
        if (pattern == LED_PATTERN_SOLID) {
            apply_rgb_hardware(red, green, blue);
        } else {
            apply_rgb_hardware(0, 0, 0);
        }
    }

    return 0;
}

int led_update(void)
{
    /* Animated patterns self-schedule via led_anim_work; no manual polling needed */
    return 0;
}

int led_off(void)
{
    return led_set_pattern(LED_PATTERN_OFF, 0, 0, 0);
}
