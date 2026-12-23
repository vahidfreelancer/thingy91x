#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/pm/device.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <math.h>
#include "high_g.h"

#if defined(CONFIG_APP_EVENT_BUS)
#include "app_events.h"
#endif

LOG_MODULE_REGISTER(high_g_driver);

#define GRAVITY_MS2 9.80665f

static const struct device *high_g_dev = NULL;
static float impact_threshold_g = 5.0f;
static float freefall_threshold_g = 0.25f;
static float latched_peak_g = 0.0f;
static bool high_g_suspended = false;

static void high_g_resume_if_needed(void)
{
#if defined(CONFIG_PM_DEVICE)
    if (high_g_dev && high_g_suspended) {
        int ret = pm_device_action_run(high_g_dev, PM_DEVICE_ACTION_RESUME);
        if (ret == 0 || ret == -EALREADY || ret == -ENOSYS) {
            high_g_suspended = false;
        } else {
            LOG_WRN("Failed to resume accelerometer device (err: %d)", ret);
        }
    }
#endif
}

int high_g_init(void)
{
    /* Thingy:91 X equips ADXL367 (ultra-low-power accel) & BMI270 (high-performance IMU) */
#if DT_NODE_HAS_STATUS(DT_ALIAS(accel_lp), okay)
    high_g_dev = DEVICE_DT_GET(DT_ALIAS(accel_lp));
#elif DT_HAS_COMPAT_STATUS_OKAY(adi_adxl367)
    high_g_dev = DEVICE_DT_GET_ANY(adi_adxl367);
#elif DT_HAS_COMPAT_STATUS_OKAY(adi_adxl372)
    high_g_dev = DEVICE_DT_GET_ANY(adi_adxl372);
#elif DT_HAS_COMPAT_STATUS_OKAY(bosch_bmi270)
    high_g_dev = DEVICE_DT_GET_ANY(bosch_bmi270);
#elif DT_HAS_COMPAT_STATUS_OKAY(bosch_bma400)
    high_g_dev = DEVICE_DT_GET_ANY(bosch_bma400);
#elif DT_HAS_COMPAT_STATUS_OKAY(analog_devices_adxl362)
    high_g_dev = DEVICE_DT_GET_ANY(analog_devices_adxl362);
#endif

    if (high_g_dev && device_is_ready(high_g_dev)) {
        LOG_INF("Motion / Impact accelerometer '%s' initialized.", high_g_dev->name);
    } else {
        LOG_WRN("Physical motion accelerometer not ready; using software simulation fallback.");
        high_g_dev = NULL;
    }

    latched_peak_g = 0.0f;
    high_g_suspended = false;
    return 0;
}

int high_g_set_threshold(float threshold_g)
{
    if (threshold_g <= 0.0f) {
        return -EINVAL;
    }
    impact_threshold_g = threshold_g;
    LOG_INF("Updated impact trigger threshold to %.2f g", (double)impact_threshold_g);
    return 0;
}

int high_g_reset_peak(void)
{
    latched_peak_g = 0.0f;
    return 0;
}

int high_g_read(struct high_g_data *data)
{
    if (!data) {
        return -EINVAL;
    }

    if (!high_g_dev) {
        static double step = 0.0;
        step += 1.0;

        data->accel_x = 0.04f * (float)sin(step * 0.2);
        data->accel_y = 0.02f * (float)cos(step * 0.15);
        data->accel_z = 1.0f + 0.05f * (float)sin(step * 0.1);

        if ((int)step % 6 == 0) {
            data->accel_x += 4.5f;
            data->accel_y += 3.2f;
            data->accel_z += 6.1f;
        }
    } else {
        high_g_resume_if_needed();

        int err = sensor_sample_fetch(high_g_dev);
        if (err < 0) {
            LOG_ERR("Failed to fetch accelerometer sample (err: %d)", err);
            data->valid = false;
            return err;
        }

        struct sensor_value accel[3];
        err = sensor_channel_get(high_g_dev, SENSOR_CHAN_ACCEL_XYZ, accel);
        if (err < 0) {
            LOG_ERR("Failed to get SENSOR_CHAN_ACCEL_XYZ (err: %d)", err);
            data->valid = false;
            return err;
        }

        data->accel_x = (float)sensor_value_to_double(&accel[0]) / GRAVITY_MS2;
        data->accel_y = (float)sensor_value_to_double(&accel[1]) / GRAVITY_MS2;
        data->accel_z = (float)sensor_value_to_double(&accel[2]) / GRAVITY_MS2;
    }

    float sum_sq = (data->accel_x * data->accel_x) +
                   (data->accel_y * data->accel_y) +
                   (data->accel_z * data->accel_z);
    data->magnitude = sqrtf(sum_sq);

    if (data->magnitude > latched_peak_g) {
        latched_peak_g = data->magnitude;
    }
    data->peak_g = latched_peak_g;

    data->impact_detected = (data->magnitude >= impact_threshold_g);
    data->freefall_detected = (data->magnitude <= freefall_threshold_g);
    data->valid = true;

#if defined(CONFIG_APP_EVENT_BUS)
    if (data->impact_detected) {
        app_events_publish_sensor_alert(APP_ALERT_HIGH_G_IMPACT, data->magnitude);
    } else if (data->freefall_detected) {
        app_events_publish_sensor_alert(APP_ALERT_FREEFALL, data->magnitude);
    }
#endif

    if (data->impact_detected) {
        LOG_WRN("[IMPACT ALERT] Magnitude %.2f g exceeded threshold %.2f g!",
                (double)data->magnitude, (double)impact_threshold_g);
    } else {
        LOG_DBG("[%s] |a|=%.2f g | Peak=%.2f g",
                high_g_dev ? "ACCEL HW" : "ACCEL SIM",
                (double)data->magnitude, (double)data->peak_g);
    }

    return 0;
}

int high_g_sleep(void)
{
    if (!high_g_dev) {
        return 0;
    }

#if defined(CONFIG_PM_DEVICE)
    if (!high_g_suspended) {
        int ret = pm_device_action_run(high_g_dev, PM_DEVICE_ACTION_SUSPEND);
        if (ret < 0 && ret != -ENOSYS && ret != -EALREADY) {
            LOG_ERR("Failed to suspend accelerometer device (err: %d)", ret);
            return ret;
        }
        high_g_suspended = true;
        LOG_DBG("Accelerometer device suspended.");
    }
#endif

    return 0;
}
