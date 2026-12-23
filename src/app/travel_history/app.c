#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <math.h>

#include "app.h"
#include "app_config.h"
#include "imu.h"
#include "gnss.h"
#include "attitude.h"
#include "kalman.h"
#include "storage.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

LOG_MODULE_REGISTER(app_travel_history);

static struct k_work_delayable log_work;
static struct kalman_filter roll_kalman;
static struct kalman_filter pitch_kalman;
static float yaw_accum = 0.0f;

static void log_work_handler(struct k_work *work)
{
    ARG_UNUSED(work);

    struct gnss_data gps = {0};
    double accel[3];
    double gyro[3];
    float roll = 0.0f;
    float pitch = 0.0f;
    float yaw = 0.0f;

    if (imu_read(accel, gyro) == 0) {
        float dt = (float)LOG_INTERVAL_MS / 1000.0f;

        double roll_acc = atan2(accel[1], accel[2]) * 180.0 / M_PI;
        double pitch_acc = atan2(-accel[0], sqrt(accel[1] * accel[1] + accel[2] * accel[2])) * 180.0 / M_PI;

        roll = kalman_update(&roll_kalman, (float)roll_acc, (float)gyro[0], dt);
        pitch = kalman_update(&pitch_kalman, (float)pitch_acc, (float)gyro[1], dt);

        yaw_accum += (float)(gyro[2] * (double)dt);
        if (yaw_accum > 180.0f) {
            yaw_accum -= 360.0f;
        } else if (yaw_accum < -180.0f) {
            yaw_accum += 360.0f;
        }
        yaw = yaw_accum;
    } else {
        LOG_WRN("Failed to read IMU data.");
    }

    if (gnss_read(&gps) != 0) {
        LOG_WRN("Failed to read GNSS position.");
        gps.valid = false;
    }

    if (gps.valid) {
        struct travel_entry entry = {
            .timestamp = (uint32_t)(k_uptime_get() / 1000),
            .latitude = gps.latitude,
            .longitude = gps.longitude,
            .altitude = gps.altitude,
            .speed = gps.speed,
            .roll = roll,
            .pitch = pitch,
            .yaw = yaw,
            .satellites = gps.satellites,
            .hdop = gps.hdop,
        };

        int err = storage_log_travel_entry(&entry);
        if (err == 0) {
            LOG_INF("[TRAVEL LOG] TS: %u | Lat: %.6f, Lon: %.6f | Roll: %.1f, Pitch: %.1f, Yaw: %.1f | Sats: %u",
                    entry.timestamp, entry.latitude, entry.longitude,
                    (double)entry.roll, (double)entry.pitch, (double)entry.yaw, entry.satellites);
        } else {
            LOG_ERR("Failed to write travel record to flash (err: %d)", err);
        }
    } else {
        LOG_INF("Awaiting valid GNSS fix...");
    }

    k_work_reschedule(&log_work, K_MSEC(LOG_INTERVAL_MS));
}

int app_init(void)
{
    LOG_INF("Initializing TravelHistory Application Profile...");

    kalman_init(&roll_kalman, KALMAN_Q_ANGLE, KALMAN_Q_BIAS, KALMAN_R_MEASURE);
    kalman_init(&pitch_kalman, KALMAN_Q_ANGLE, KALMAN_Q_BIAS, KALMAN_R_MEASURE);
    yaw_accum = 0.0f;

    int err = imu_init();
    if (err < 0) {
        LOG_ERR("IMU Initialization failed (err: %d)", err);
        return err;
    }

    err = gnss_init();
    if (err < 0) {
        LOG_ERR("GNSS Initialization failed (err: %d)", err);
        return err;
    }

    err = storage_init();
    if (err < 0) {
        LOG_ERR("Storage Service Initialization failed (err: %d)", err);
        return err;
    }

    k_work_init_delayable(&log_work, log_work_handler);
    return 0;
}

void app_run(void)
{
    LOG_INF("Running TravelHistory Application...");
    k_work_reschedule(&log_work, K_NO_WAIT);

    while (1) {
        k_sleep(K_FOREVER);
    }
}
