#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/pm/device.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <stdlib.h>
#include <math.h>
#include "pmic.h"

#if defined(CONFIG_REGULATOR)
#include <zephyr/drivers/regulator.h>
#endif

#if defined(CONFIG_APP_EVENT_BUS)
#include "app_events.h"
#endif

LOG_MODULE_REGISTER(pmic_driver);

#define NOMINAL_BATTERY_CAPACITY_MAH   1350   /* Thingy:91 X LiPo battery nominal capacity (1350 mAh) */
#define LOW_BATTERY_ALERT_THRESHOLD    15.0f  /* Low battery alert at 15.0% SoC */

static const struct device *pmic_dev = NULL;
static const struct device *sensor_rail_dev = NULL;
static bool pmic_suspended = false;
static bool low_batt_latched = false;

static float calculate_soc_from_ocv(uint16_t voltage_mv)
{
    if (voltage_mv >= 4200) {
        return 100.0f;
    } else if (voltage_mv >= 4000) {
        return 80.0f + ((float)(voltage_mv - 4000) / 200.0f) * 20.0f;
    } else if (voltage_mv >= 3800) {
        return 40.0f + ((float)(voltage_mv - 3800) / 200.0f) * 40.0f;
    } else if (voltage_mv >= 3600) {
        return 10.0f + ((float)(voltage_mv - 3600) / 200.0f) * 30.0f;
    } else if (voltage_mv >= 3000) {
        return ((float)(voltage_mv - 3000) / 600.0f) * 10.0f;
    }
    return 0.0f;
}

static void pmic_resume_if_needed(void)
{
#if defined(CONFIG_PM_DEVICE)
    if (pmic_dev && pmic_suspended) {
        int ret = pm_device_action_run(pmic_dev, PM_DEVICE_ACTION_RESUME);
        if (ret == 0 || ret == -EALREADY || ret == -ENOSYS) {
            pmic_suspended = false;
        }
    }
#endif
}

int pmic_init(void)
{
    /* Bind specifically to the nPM1300 charger sensor child node (not the MFD parent) */
#if DT_NODE_HAS_STATUS(DT_NODELABEL(npm1300_charger), okay)
    pmic_dev = DEVICE_DT_GET(DT_NODELABEL(npm1300_charger));
#elif DT_HAS_COMPAT_STATUS_OKAY(nordic_npm1300_charger)
    pmic_dev = DEVICE_DT_GET_ANY(nordic_npm1300_charger);
#elif DT_HAS_COMPAT_STATUS_OKAY(maxim_max17048)
    pmic_dev = DEVICE_DT_GET_ANY(maxim_max17048);
#elif DT_HAS_COMPAT_STATUS_OKAY(adi_adp5360)
    pmic_dev = DEVICE_DT_GET_ANY(adi_adp5360);
#endif

    if (pmic_dev && device_is_ready(pmic_dev) && pmic_dev->api) {
        LOG_INF("PMIC Charger / Fuel Gauge '%s' initialized.", pmic_dev->name);
    } else {
        LOG_WRN("Physical PMIC charger sensor API not ready; using simulation fallback.");
        pmic_dev = NULL;
    }

#if defined(CONFIG_REGULATOR) && DT_NODE_HAS_STATUS(DT_NODELABEL(ldsw_sensors), okay)
    sensor_rail_dev = DEVICE_DT_GET(DT_NODELABEL(ldsw_sensors));
    if (sensor_rail_dev && !device_is_ready(sensor_rail_dev)) {
        sensor_rail_dev = NULL;
    }
#endif

    pmic_suspended = false;
    low_batt_latched = false;
    return 0;
}

int pmic_read(struct pmic_battery_data *data)
{
    if (!data) {
        return -EINVAL;
    }

    if (!pmic_dev || !device_is_ready(pmic_dev) || !pmic_dev->api) {
        static float sim_voltage = 4150.0f;
        sim_voltage -= 2.5f;
        if (sim_voltage < 3300.0f) {
            sim_voltage = 4150.0f;
        }

        data->voltage_mv = (uint16_t)sim_voltage;
        data->current_ma = -45;
        data->charge_status = PMIC_DISCHARGING;
        data->soc_percent = calculate_soc_from_ocv(data->voltage_mv);
    } else {
        pmic_resume_if_needed();

        struct sensor_value val_v, val_i, val_soc;
        int err = sensor_sample_fetch(pmic_dev);
        if (err < 0) {
            LOG_ERR("Failed to fetch PMIC charger sample (err: %d)", err);
            data->valid = false;
            return err;
        }

        if (sensor_channel_get(pmic_dev, SENSOR_CHAN_GAUGE_VOLTAGE, &val_v) == 0) {
            double v_mv = sensor_value_to_double(&val_v) * 1000.0;
            data->voltage_mv = (v_mv > 0.0) ? (uint16_t)v_mv : 0U;
        } else {
            data->voltage_mv = 3700;
        }

        if (sensor_channel_get(pmic_dev, SENSOR_CHAN_GAUGE_AVG_CURRENT, &val_i) == 0) {
            /* nPM1300 reports discharge current as positive or negative depending on mode; preserve mA */
            data->current_ma = (int16_t)(sensor_value_to_double(&val_i) * 1000.0);
        } else {
            data->current_ma = 0;
        }

        if (sensor_channel_get(pmic_dev, SENSOR_CHAN_GAUGE_STATE_OF_CHARGE, &val_soc) == 0) {
            data->soc_percent = (float)sensor_value_to_double(&val_soc);
        } else {
            data->soc_percent = calculate_soc_from_ocv(data->voltage_mv);
        }

        if (data->current_ma > 5) {
            data->charge_status = (data->soc_percent >= 99.0f) ? PMIC_CHARGED : PMIC_CHARGING;
        } else {
            data->charge_status = PMIC_DISCHARGING;
        }
    }

    data->power_mw = ((float)data->voltage_mv * (float)abs(data->current_ma)) / 1000.0f;
    data->remaining_capacity_mah = (uint16_t)((float)NOMINAL_BATTERY_CAPACITY_MAH * (data->soc_percent / 100.0f));
    data->low_battery_alert = (data->soc_percent < LOW_BATTERY_ALERT_THRESHOLD);
    data->valid = true;

#if defined(CONFIG_APP_EVENT_BUS)
    if (data->low_battery_alert && !low_batt_latched) {
        app_events_publish_sensor_alert(APP_ALERT_LOW_BATTERY, data->soc_percent);
    }
#endif
    low_batt_latched = data->low_battery_alert;

    LOG_DBG("[%s] V=%u mV | SoC=%.1f%% | I=%d mA | P=%.2f mW | Rem=%u mAh",
            pmic_dev ? "PMIC HW" : "PMIC SIM",
            data->voltage_mv, (double)data->soc_percent, data->current_ma,
            (double)data->power_mw, data->remaining_capacity_mah);

    return 0;
}

int pmic_set_rail_state(bool enable)
{
#if defined(CONFIG_REGULATOR)
    if (sensor_rail_dev) {
        int err = enable ? regulator_enable(sensor_rail_dev) : regulator_disable(sensor_rail_dev);
        if (err < 0 && err != -EALREADY) {
            LOG_ERR("Failed to set sensor LDO2 rail to %d (err: %d)", (int)enable, err);
            return err;
        }
        LOG_INF("PMIC sensor rail (LDO2) %s.", enable ? "ENABLED" : "DISABLED");
        return 0;
    }
#endif
    LOG_DBG("PMIC sensor rail control unavailable; requested state=%d", (int)enable);
    return 0;
}

int pmic_sleep(void)
{
    if (!pmic_dev || !device_is_ready(pmic_dev)) {
        return 0;
    }

#if defined(CONFIG_PM_DEVICE)
    if (!pmic_suspended) {
        int ret = pm_device_action_run(pmic_dev, PM_DEVICE_ACTION_SUSPEND);
        if (ret < 0 && ret != -ENOSYS && ret != -EALREADY) {
            LOG_ERR("Failed to suspend PMIC device (err: %d)", ret);
            return ret;
        }
        pmic_suspended = true;
    }
#endif

    return 0;
}
