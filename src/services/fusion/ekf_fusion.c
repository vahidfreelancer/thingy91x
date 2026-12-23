#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <math.h>
#include <string.h>
#include "ekf_fusion.h"

LOG_MODULE_REGISTER(ekf_fusion_service);

#define M_PI_F     3.14159265358979323846f
#define DEG_TO_RAD (M_PI_F / 180.0f)
#define RAD_TO_DEG (180.0f / M_PI_F)

static void sync_public_state(struct ekf_state *state)
{
    state->q[0] = state->core.q.q0;
    state->q[1] = state->core.q.q1;
    state->q[2] = state->core.q.q2;
    state->q[3] = state->core.q.q3;

    state->gyro_bias[0] = state->core.gyro_bias[0];
    state->gyro_bias[1] = state->core.gyro_bias[1];
    state->gyro_bias[2] = state->core.gyro_bias[2];

    float r = 0.0f, p = 0.0f, y = 0.0f;
    ekf_get_attitude(&state->core, &r, &p, &y);
    if (y < 0.0f) {
        y += 360.0f;
    }

    state->roll_deg = r;
    state->pitch_deg = p;
    state->yaw_deg = y;
}

int ekf_fusion_init(struct ekf_state *state)
{
    if (!state) {
        return -EINVAL;
    }

    memset(state, 0, sizeof(*state));

    struct ekf_config cfg = {
        .q_gyro = 1e-4f,
        .q_gyro_bias = 1e-6f,
        .r_accel = 2e-2f,
        .r_yaw = 5e-2f,
    };

    ekf_init(&state->core, &cfg, 0.0f, 0.0f, 0.0f);
    sync_public_state(state);
    state->initialized = true;

    LOG_INF("9-DOF EKF AHRS service initialized (7-state Jacobian + tilt-compensated compass).");
    return 0;
}

int ekf_fusion_predict(struct ekf_state *state, float gyro_x, float gyro_y, float gyro_z, float dt)
{
    if (!state || !state->initialized || dt <= 0.0f) {
        return -EINVAL;
    }

    const float gyro_rad[3] = {gyro_x, gyro_y, gyro_z};
    ekf_predict(&state->core, gyro_rad, dt);
    sync_public_state(state);
    return 0;
}

int ekf_fusion_update(struct ekf_state *state, float accel_x, float accel_y, float accel_z,
                      float mag_x, float mag_y, float mag_z)
{
    if (!state || !state->initialized) {
        return -EINVAL;
    }

    /* Normalize acceleration vector to ~1g units so both m/s^2 and g inputs work cleanly */
    float a_norm = sqrtf(accel_x * accel_x + accel_y * accel_y + accel_z * accel_z);
    if (a_norm > 1e-3f) {
        /* If passed in m/s^2 (~9.81), scale to g so ekf_update_accel's 0.85..1.15g gate works */
        float scale = (a_norm > 4.5f) ? (1.0f / 9.80665f) : 1.0f;
        const float accel_g[3] = {
            accel_x * scale,
            accel_y * scale,
            accel_z * scale
        };
        (void)ekf_update_accel(&state->core, accel_g);
    }

    /* Tilt-compensated 3D magnetometer heading update */
    float m_norm = sqrtf(mag_x * mag_x + mag_y * mag_y + mag_z * mag_z);
    if (m_norm > 1e-3f) {
        float mx = mag_x / m_norm;
        float my = mag_y / m_norm;
        float mz = mag_z / m_norm;

        float r_deg = 0.0f, p_deg = 0.0f, y_deg = 0.0f;
        ekf_get_attitude(&state->core, &r_deg, &p_deg, &y_deg);

        float phi = r_deg * DEG_TO_RAD;
        float theta = p_deg * DEG_TO_RAD;

        float b_xh = mx * cosf(theta) + my * sinf(phi) * sinf(theta) + mz * cosf(phi) * sinf(theta);
        float b_yh = my * cosf(phi) - mz * sinf(phi);

        float yaw_meas_deg = atan2f(-b_yh, b_xh) * RAD_TO_DEG;
        (void)ekf_update_yaw(&state->core, yaw_meas_deg);
    }

    sync_public_state(state);

    LOG_DBG("[EKF FUSED] Roll: %.2f deg | Pitch: %.2f deg | Yaw: %.2f deg",
            (double)state->roll_deg, (double)state->pitch_deg, (double)state->yaw_deg);

    return 0;
}

int ekf_fusion_get_orientation(const struct ekf_state *state, float *roll, float *pitch, float *yaw)
{
    if (!state || !roll || !pitch || !yaw) {
        return -EINVAL;
    }

    *roll = state->roll_deg;
    *pitch = state->pitch_deg;
    *yaw = state->yaw_deg;
    return 0;
}
