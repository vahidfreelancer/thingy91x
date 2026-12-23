#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <math.h>

#include "app.h"
#include "app_config.h"
#include "imu.h"
#include "magnetometer.h"
#include "ekf.h"

LOG_MODULE_REGISTER(app_autopilot);

#ifndef M_PI_F
#define M_PI_F 3.14159265358979323846f
#endif

#define DEG_TO_RAD_F (M_PI_F / 180.0f)
#define RAD_TO_DEG_F (180.0f / M_PI_F)

static struct ekf_filter filter;
K_THREAD_STACK_DEFINE(control_thread_stack, APP_MAIN_THREAD_STACK_SIZE);
static struct k_thread control_thread_data;

static void control_thread_entry(void *p1, void *p2, void *p3)
{
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    LOG_INF("Real-time cooperative control thread started (priority %d, stack %d B).",
            APP_MAIN_THREAD_PRIORITY, APP_MAIN_THREAD_STACK_SIZE);

    double accel_d[3];
    double gyro_d[3];
    float accel_g[3];
    float gyro_rad[3];
    struct mag_sensor_data mag_data;

    float roll = 0.0f, pitch = 0.0f, yaw = 0.0f;
    int64_t log_timestamp = 0;
    uint32_t step_count = 0;
    const float dt = (float)CONTROL_LOOP_PERIOD_MS / 1000.0f;

    while (1) {
        if (imu_read(accel_d, gyro_d) == 0) {
            /* Scale m/s^2 -> g for ekf_update_accel dynamic-acceleration gate */
            accel_g[0] = (float)accel_d[0] / 9.80665f;
            accel_g[1] = (float)accel_d[1] / 9.80665f;
            accel_g[2] = (float)accel_d[2] / 9.80665f;

            gyro_rad[0] = (float)gyro_d[0] * DEG_TO_RAD_F;
            gyro_rad[1] = (float)gyro_d[1] * DEG_TO_RAD_F;
            gyro_rad[2] = (float)gyro_d[2] * DEG_TO_RAD_F;

            ekf_predict(&filter, gyro_rad, dt);
            (void)ekf_update_accel(&filter, accel_g);

            /* Fuse tilt-compensated 3D magnetometer heading at ~5 Hz */
            if (++step_count % 10U == 0U && mag_sensor_read(&mag_data) == 0 && mag_data.valid) {
                ekf_get_attitude(&filter, &roll, &pitch, &yaw);
                float m_norm = mag_data.magnitude_ut;
                if (m_norm > 1e-3f) {
                    float mx = mag_data.mag_x_ut / m_norm;
                    float my = mag_data.mag_y_ut / m_norm;
                    float mz = mag_data.mag_z_ut / m_norm;
                    float phi = roll * DEG_TO_RAD_F;
                    float theta = pitch * DEG_TO_RAD_F;

                    float b_xh = mx * cosf(theta) + my * sinf(phi) * sinf(theta) + mz * cosf(phi) * sinf(theta);
                    float b_yh = my * cosf(phi) - mz * sinf(phi);
                    float yaw_meas_deg = atan2f(-b_yh, b_xh) * RAD_TO_DEG_F;
                    (void)ekf_update_yaw(&filter, yaw_meas_deg);
                }
            }

            ekf_get_attitude(&filter, &roll, &pitch, &yaw);

            int64_t now = k_uptime_get();
            if (now - log_timestamp >= 500LL) {
                log_timestamp = now;
                LOG_INF("EKF Attitude: Roll = %6.2f | Pitch = %6.2f | Yaw = %6.2f (deg)",
                        (double)roll, (double)pitch, (double)yaw);
                LOG_INF("Gyro Bias:    X = %.4f | Y = %.4f | Z = %.4f (deg/s)",
                        (double)(filter.gyro_bias[0] * RAD_TO_DEG_F),
                        (double)(filter.gyro_bias[1] * RAD_TO_DEG_F),
                        (double)(filter.gyro_bias[2] * RAD_TO_DEG_F));
            }
        } else {
            LOG_WRN("Failed to read IMU sensor data.");
        }

        /* Mandatory yield in cooperative thread to prevent lower-priority starvation */
        k_sleep(K_MSEC(CONTROL_LOOP_PERIOD_MS));
    }
}

int app_init(void)
{
    LOG_INF("Initializing Autopilot Profile...");

    int err = imu_init();
    if (err < 0) {
        LOG_ERR("Failed to initialize IMU driver (err: %d)", err);
        return err;
    }

    (void)mag_sensor_init();

    struct ekf_config config = {
        .q_gyro = 1e-4f,
        .q_gyro_bias = 1e-6f,
        .r_accel = 1e-2f,
        .r_yaw = 2e-2f,
    };

    ekf_init(&filter, &config, 0.0f, 0.0f, 0.0f);
    return 0;
}

void app_run(void)
{
    LOG_INF("Running Autopilot System...");

    k_thread_create(&control_thread_data, control_thread_stack,
                    K_THREAD_STACK_SIZEOF(control_thread_stack),
                    control_thread_entry, NULL, NULL, NULL,
                    APP_MAIN_THREAD_PRIORITY, 0, K_NO_WAIT);

    while (1) {
        k_sleep(K_FOREVER);
    }
}
