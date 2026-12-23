#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "app.h"
#include "app_config.h"
#include "environment.h"
#include "pmic.h"
#include "led.h"
#include "storage.h"

LOG_MODULE_REGISTER(app_env_monitor);

static struct k_work_delayable sensor_sample_work;
static struct k_work_delayable uplink_work;
static struct env_sensor_data env_data;
static struct pmic_battery_data batt_data;
static uint32_t queued_samples = 0;

static void sensor_sample_handler(struct k_work *work)
{
    ARG_UNUSED(work);

    int err = env_sensor_read(&env_data);
    if (err == 0 && env_data.valid) {
        queued_samples++;
        LOG_INF("[ENV SAMPLE #%u] Temp: %.2f C | Hum: %.2f%% | Press: %.2f hPa | Gas: %.0f Ohm | IAQ: %u",
                queued_samples,
                (double)env_data.temperature, (double)env_data.humidity,
                (double)env_data.pressure, (double)env_data.gas_resistance,
                env_data.iaq_index);
    } else {
        LOG_ERR("Failed to read environmental measurements (err: %d)", err);
    }

    /* Immediately suspend sensor into low-power PM state between sample windows */
    (void)env_sensor_sleep();

    if (pmic_read(&batt_data) == 0 && batt_data.valid) {
        LOG_DBG("[ENV BATTERY] V=%u mV | SoC=%.1f%%",
                batt_data.voltage_mv, (double)batt_data.soc_percent);
    }
    (void)pmic_sleep();

    k_work_reschedule(&sensor_sample_work, K_SECONDS(SENSOR_READ_INTERVAL_SEC));
}

static void uplink_handler(struct k_work *work)
{
    ARG_UNUSED(work);

    LOG_INF("Periodic telemetry window: %u environmental samples ready for uplink.", queued_samples);
    queued_samples = 0;

    k_work_reschedule(&uplink_work, K_SECONDS(UPLINK_INTERVAL_SEC));
}

int app_init(void)
{
    LOG_INF("Initializing Environmental Monitor Profile (Ultra-Low Power)...");

    (void)env_sensor_init();
    (void)pmic_init();
    (void)led_driver_init();
    (void)storage_init();

    led_set_pattern(LED_PATTERN_BREATHE, 0, 128, 64);

    k_work_init_delayable(&sensor_sample_work, sensor_sample_handler);
    k_work_init_delayable(&uplink_work, uplink_handler);

    return 0;
}

void app_run(void)
{
    LOG_INF("Running Environmental Monitor Node...");

    k_work_reschedule(&sensor_sample_work, K_NO_WAIT);
    k_work_reschedule(&uplink_work, K_SECONDS(UPLINK_INTERVAL_SEC));

    while (1) {
        k_sleep(K_FOREVER);
    }
}
