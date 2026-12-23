#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/pm/device.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <math.h>
#include "imu.h"

LOG_MODULE_REGISTER(imu_driver);

#define RAD_TO_DEG_D (180.0 / 3.14159265358979323846)

static const struct device *imu_dev = NULL;
static bool imu_suspended = false;

static void imu_resume_if_needed(void)
{
#if defined(CONFIG_PM_DEVICE)
    if (imu_dev && imu_suspended) {
        int ret = pm_device_action_run(imu_dev, PM_DEVICE_ACTION_RESUME);
        if (ret == 0 || ret == -EALREADY || ret == -ENOSYS) {
            imu_suspended = false;
        } else {
            LOG_WRN("Failed to resume IMU device (err: %d)", ret);
        }
    }
#endif
}

int imu_init(void)
{
#if DT_NODE_HAS_STATUS(DT_ALIAS(imu_sensor), okay)
    imu_dev = DEVICE_DT_GET(DT_ALIAS(imu_sensor));
#elif DT_HAS_COMPAT_STATUS_OKAY(bosch_bmi270)
    imu_dev = DEVICE_DT_GET_ANY(bosch_bmi270);
#elif DT_HAS_COMPAT_STATUS_OKAY(adi_adxl367)
    imu_dev = DEVICE_DT_GET_ANY(adi_adxl367);
#elif DT_HAS_COMPAT_STATUS_OKAY(analog_devices_adxl362)
    imu_dev = DEVICE_DT_GET_ANY(analog_devices_adxl362);
#endif

    if (imu_dev && device_is_ready(imu_dev)) {
        LOG_INF("6-Axis IMU device '%s' initialized.", imu_dev->name);
    } else {
        LOG_WRN("Physical IMU device not ready; using software simulation fallback.");
        imu_dev = NULL;
    }

    imu_suspended = false;
    return 0;
}

int imu_read(double accel[3], double gyro[3])
{
    if (!accel || !gyro) {
        return -EINVAL;
    }

    if (!imu_dev) {
        static double mock_time = 0.0;
        mock_time += 1.0;

        accel[0] = 0.05 * sin(mock_time * 0.1);
        accel[1] = 0.03 * cos(mock_time * 0.2);
        accel[2] = 9.80665 + 0.02 * sin(mock_time * 0.3);

        gyro[0] = 0.2 * sin(mock_time * 0.1);
        gyro[1] = 0.1 * cos(mock_time * 0.15);
        gyro[2] = 0.05 * sin(mock_time * 0.05);
        return 0;
    }

    imu_resume_if_needed();

    struct sensor_value val_accel[3];
    struct sensor_value val_gyro[3];

    int err = sensor_sample_fetch(imu_dev);
    if (err < 0) {
        LOG_ERR("Failed to fetch IMU sample (err: %d)", err);
        return err;
    }

    err = sensor_channel_get(imu_dev, SENSOR_CHAN_ACCEL_XYZ, val_accel);
    if (err < 0) {
        LOG_ERR("Failed to get IMU Accel data (err: %d)", err);
        return err;
    }

    accel[0] = sensor_value_to_double(&val_accel[0]);
    accel[1] = sensor_value_to_double(&val_accel[1]);
    accel[2] = sensor_value_to_double(&val_accel[2]);

    err = sensor_channel_get(imu_dev, SENSOR_CHAN_GYRO_XYZ, val_gyro);
    if (err < 0) {
        gyro[0] = 0.0;
        gyro[1] = 0.0;
        gyro[2] = 0.0;
    } else {
        /* Zephyr SENSOR_CHAN_GYRO_XYZ returns rad/s; convert to deg/s per imu.h contract */
        gyro[0] = sensor_value_to_double(&val_gyro[0]) * RAD_TO_DEG_D;
        gyro[1] = sensor_value_to_double(&val_gyro[1]) * RAD_TO_DEG_D;
        gyro[2] = sensor_value_to_double(&val_gyro[2]) * RAD_TO_DEG_D;
    }

    return 0;
}

int imu_sleep(void)
{
    if (!imu_dev) {
        return 0;
    }

#if defined(CONFIG_PM_DEVICE)
    if (!imu_suspended) {
        int ret = pm_device_action_run(imu_dev, PM_DEVICE_ACTION_SUSPEND);
        if (ret < 0 && ret != -ENOSYS && ret != -EALREADY) {
            LOG_ERR("Failed to suspend IMU device (err: %d)", ret);
            return ret;
        }
        imu_suspended = true;
        LOG_DBG("IMU device suspended.");
    }
#endif

    return 0;
}
