#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/pm/device.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <math.h>
#include "magnetometer.h"

#if defined(CONFIG_APP_EVENT_BUS)
#include "app_events.h"
#endif

LOG_MODULE_REGISTER(mag_driver);

#define M_PI_F                       3.14159265358979323846f
/* Zephyr SENSOR_CHAN_MAGN_XYZ reports magnetic flux density in Gauss (1 G = 100 uT) */
#define GAUSS_TO_MICROTESLA          100.0f
#define MAGNETIC_TAMPER_THRESHOLD_UT 250.0f

static const struct device *mag_dev = NULL;
static bool mag_suspended = false;
static bool tamper_latched = false;

static void mag_resume_if_needed(void)
{
#if defined(CONFIG_PM_DEVICE)
    if (mag_dev && mag_suspended) {
        int ret = pm_device_action_run(mag_dev, PM_DEVICE_ACTION_RESUME);
        if (ret == 0 || ret == -EALREADY || ret == -ENOSYS) {
            mag_suspended = false;
        } else {
            LOG_WRN("Failed to resume magnetometer device (err: %d)", ret);
        }
    }
#endif
}

int mag_sensor_init(void)
{
#if DT_NODE_HAS_STATUS(DT_ALIAS(mag_sensor), okay)
    mag_dev = DEVICE_DT_GET(DT_ALIAS(mag_sensor));
#elif DT_HAS_COMPAT_STATUS_OKAY(bosch_bmm350)
    mag_dev = DEVICE_DT_GET_ANY(bosch_bmm350);
#elif DT_HAS_COMPAT_STATUS_OKAY(bosch_bmm150)
    mag_dev = DEVICE_DT_GET_ANY(bosch_bmm150);
#elif DT_HAS_COMPAT_STATUS_OKAY(st_lis3mdl)
    mag_dev = DEVICE_DT_GET_ANY(st_lis3mdl);
#endif

    if (mag_dev && device_is_ready(mag_dev)) {
        LOG_INF("3-Axis Magnetometer device '%s' initialized.", mag_dev->name);
    } else {
        LOG_WRN("Physical magnetometer not ready; using software simulation fallback.");
        mag_dev = NULL;
    }

    mag_suspended = false;
    tamper_latched = false;
    return 0;
}

int mag_sensor_read(struct mag_sensor_data *data)
{
    if (!data) {
        return -EINVAL;
    }

    if (!mag_dev) {
        static float sim_angle = 45.0f;
        sim_angle += 12.5f;
        if (sim_angle >= 360.0f) {
            sim_angle -= 360.0f;
        }

        float rad = sim_angle * (M_PI_F / 180.0f);
        data->mag_x_ut = 30.0f * cosf(rad);
        data->mag_y_ut = 30.0f * sinf(rad);
        data->mag_z_ut = -33.5f;
    } else {
        mag_resume_if_needed();

        struct sensor_value val[3];
        int err = sensor_sample_fetch(mag_dev);
        if (err < 0) {
            LOG_ERR("Failed to fetch magnetometer sample (err: %d)", err);
            data->valid = false;
            return err;
        }

        err = sensor_channel_get(mag_dev, SENSOR_CHAN_MAGN_XYZ, val);
        if (err < 0) {
            LOG_ERR("Failed to get SENSOR_CHAN_MAGN_XYZ channel (err: %d)", err);
            data->valid = false;
            return err;
        }

        /* Convert Gauss -> microteslas (1 Gauss = 100 uT) */
        data->mag_x_ut = (float)sensor_value_to_double(&val[0]) * GAUSS_TO_MICROTESLA;
        data->mag_y_ut = (float)sensor_value_to_double(&val[1]) * GAUSS_TO_MICROTESLA;
        data->mag_z_ut = (float)sensor_value_to_double(&val[2]) * GAUSS_TO_MICROTESLA;
    }

    data->magnitude_ut = sqrtf(data->mag_x_ut * data->mag_x_ut +
                               data->mag_y_ut * data->mag_y_ut +
                               data->mag_z_ut * data->mag_z_ut);

    float heading = atan2f(data->mag_y_ut, data->mag_x_ut) * (180.0f / M_PI_F);
    if (heading < 0.0f) {
        heading += 360.0f;
    }
    data->heading_deg = heading;
    data->tamper_detected = (data->magnitude_ut > MAGNETIC_TAMPER_THRESHOLD_UT);
    data->valid = true;

#if defined(CONFIG_APP_EVENT_BUS)
    if (data->tamper_detected && !tamper_latched) {
        app_events_publish_sensor_alert(APP_ALERT_MAGNETIC_TAMPER, data->magnitude_ut);
    }
#endif
    tamper_latched = data->tamper_detected;

    LOG_DBG("[%s] Bx=%.1f, By=%.1f, Bz=%.1f uT | |B|=%.1f uT | Heading=%.1f deg",
            mag_dev ? "MAG HW" : "MAG SIM",
            (double)data->mag_x_ut, (double)data->mag_y_ut, (double)data->mag_z_ut,
            (double)data->magnitude_ut, (double)data->heading_deg);

    return 0;
}

int mag_sensor_sleep(void)
{
    if (!mag_dev) {
        return 0;
    }

#if defined(CONFIG_PM_DEVICE)
    if (!mag_suspended) {
        int ret = pm_device_action_run(mag_dev, PM_DEVICE_ACTION_SUSPEND);
        if (ret < 0 && ret != -ENOSYS && ret != -EALREADY) {
            LOG_ERR("Failed to suspend magnetometer device (err: %d)", ret);
            return ret;
        }
        mag_suspended = true;
        LOG_DBG("Magnetometer sensor suspended.");
    }
#endif

    return 0;
}
