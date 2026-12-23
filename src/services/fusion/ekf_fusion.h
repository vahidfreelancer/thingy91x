#ifndef EKF_FUSION_H
#define EKF_FUSION_H

#include <stdint.h>
#include <stdbool.h>
#include "ekf.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Extended Kalman Filter 9-DOF AHRS State Container.
 * Wraps the rigorous 7-state Jacobian EKF engine (src/libraries/ekf) with
 * tilt-compensated 3-axis magnetometer heading fusion.
 */
struct ekf_state {
    struct ekf_filter core; /**< Underlying 7-state Jacobian & covariance EKF */
    float q[4];             /**< Unit Orientation Quaternion [q0, q1, q2, q3] */
    float gyro_bias[3];     /**< Gyroscope zero-rate bias vector [bx, by, bz] (rad/s) */
    float roll_deg;         /**< Fused Roll angle in degrees (-180.0 to 180.0) */
    float pitch_deg;        /**< Fused Pitch angle in degrees (-90.0 to 90.0) */
    float yaw_deg;          /**< Fused Yaw / Compass Heading angle in degrees (0.0 to 360.0) */
    bool initialized;       /**< True if filter has completed initialization */
};

/**
 * @brief Initialize the Extended Kalman Filter state vector and covariance matrices.
 */
int ekf_fusion_init(struct ekf_state *state);

/**
 * @brief EKF Prediction Step: Integrates 3-axis Gyroscope angular velocity (rad/s).
 */
int ekf_fusion_predict(struct ekf_state *state, float gyro_x, float gyro_y, float gyro_z, float dt);

/**
 * @brief EKF Measurement Update Step: Fuses 3-Axis Accelerometer and 3-Axis Magnetometer.
 */
int ekf_fusion_update(struct ekf_state *state, float accel_x, float accel_y, float accel_z,
                      float mag_x, float mag_y, float mag_z);

/**
 * @brief Retrieve current 3D Euler Orientation Angles (Roll, Pitch, Yaw in degrees).
 */
int ekf_fusion_get_orientation(const struct ekf_state *state, float *roll, float *pitch, float *yaw);

#ifdef __cplusplus
}
#endif

#endif /* EKF_FUSION_H */
