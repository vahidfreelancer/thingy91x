#ifndef APP_GLOBAL_CONFIG_H
#define APP_GLOBAL_CONFIG_H

/*
 * Centralized Application Thread & Profile Configurations (GEMINI.md Section 3).
 * Maps Kconfig symbols to compile-time constants across all deployment profiles.
 */

#ifdef CONFIG_APP_MAIN_THREAD_PRIORITY
#define APP_MAIN_THREAD_PRIORITY      CONFIG_APP_MAIN_THREAD_PRIORITY
#else
#define APP_MAIN_THREAD_PRIORITY      5
#endif

#ifdef CONFIG_APP_MAIN_THREAD_STACK_SIZE
#define APP_MAIN_THREAD_STACK_SIZE    CONFIG_APP_MAIN_THREAD_STACK_SIZE
#else
#define APP_MAIN_THREAD_STACK_SIZE    2048
#endif

/* Asset Tracker Defaults */
#define TELEMETRY_PUBLISH_INTERVAL_SEC   5
#define LOW_BATTERY_THRESHOLD_PERCENT    15

/* Autopilot Real-Time Cooperative Control Loop Defaults */
#define IMU_SAMPLING_RATE_HZ             100
#define CONTROL_LOOP_RATE_HZ             50
#define IMU_SAMPLING_PERIOD_MS           (1000 / IMU_SAMPLING_RATE_HZ)
#define CONTROL_LOOP_PERIOD_MS           (1000 / CONTROL_LOOP_RATE_HZ)

/* Environmental Monitor Defaults */
#ifdef CONFIG_APP_ENV_MONITOR_REPORT_INTERVAL_SEC
#define ENV_REPORT_INTERVAL_SEC          CONFIG_APP_ENV_MONITOR_REPORT_INTERVAL_SEC
#else
#define ENV_REPORT_INTERVAL_SEC          21600
#endif

#ifdef CONFIG_APP_ENV_MONITOR_ATTITUDE_INTERVAL_SEC
#define ENV_ATTITUDE_INTERVAL_SEC        CONFIG_APP_ENV_MONITOR_ATTITUDE_INTERVAL_SEC
#else
#define ENV_ATTITUDE_INTERVAL_SEC        900
#endif

#define ENV_ATTITUDE_MAX_SAMPLES         24

#ifdef CONFIG_APP_ENV_MONITOR_LTE_ATTACH_TIMEOUT_SEC
#define ENV_LTE_ATTACH_TIMEOUT_SEC       CONFIG_APP_ENV_MONITOR_LTE_ATTACH_TIMEOUT_SEC
#else
#define ENV_LTE_ATTACH_TIMEOUT_SEC       90
#endif

#ifdef CONFIG_APP_ENV_MONITOR_SERVER_HOST
#define ENV_SERVER_HOST                  CONFIG_APP_ENV_MONITOR_SERVER_HOST
#else
#define ENV_SERVER_HOST                  "s4.sytemonitor.co.uk"
#endif

#ifdef CONFIG_APP_ENV_MONITOR_SERVER_FALLBACK_IP
#define ENV_SERVER_FALLBACK_IP           CONFIG_APP_ENV_MONITOR_SERVER_FALLBACK_IP
#else
#define ENV_SERVER_FALLBACK_IP           "31.187.72.179"
#endif

#ifdef CONFIG_APP_ENV_MONITOR_SERVER_PORT
#define ENV_SERVER_PORT                  CONFIG_APP_ENV_MONITOR_SERVER_PORT
#else
#define ENV_SERVER_PORT                  1200
#endif

#define ENV_JSON_BUFFER_SIZE             2560
#define SENSOR_READ_INTERVAL_SEC         ENV_ATTITUDE_INTERVAL_SEC
#define UPLINK_INTERVAL_SEC              ENV_REPORT_INTERVAL_SEC

#ifdef CONFIG_APP_ENV_MONITOR_CRYPTO_KEY_HEX
#define ENV_CRYPTO_KEY_HEX               CONFIG_APP_ENV_MONITOR_CRYPTO_KEY_HEX
#else
#define ENV_CRYPTO_KEY_HEX               "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
#endif

/* Travel History Logger Defaults */
#define LOG_INTERVAL_MS                  1000
#define ATTITUDE_FILTER_ALPHA            0.98f
#define KALMAN_Q_ANGLE                   0.001f
#define KALMAN_Q_BIAS                    0.003f
#define KALMAN_R_MEASURE                 0.030f

/* Hardware Diagnostic & Remote TCP Command Suite Defaults */
#ifdef CONFIG_APP_HW_TEST_SERVER_HOST
#define SERVER_HOST                      CONFIG_APP_HW_TEST_SERVER_HOST
#else
#define SERVER_HOST                      "s4.sytemonitor.co.uk"
#endif

#ifdef CONFIG_APP_HW_TEST_SERVER_FALLBACK_IP
#define SERVER_FALLBACK_IP               CONFIG_APP_HW_TEST_SERVER_FALLBACK_IP
#else
#define SERVER_FALLBACK_IP               "31.187.72.179"
#endif

#ifdef CONFIG_APP_HW_TEST_SERVER_PORT
#define SERVER_PORT                      CONFIG_APP_HW_TEST_SERVER_PORT
#else
#define SERVER_PORT                      1200
#endif

#ifdef CONFIG_APP_HW_TEST_INACTIVITY_TIMEOUT_SEC
#define INACTIVITY_TIMEOUT_SEC           CONFIG_APP_HW_TEST_INACTIVITY_TIMEOUT_SEC
#else
#define INACTIVITY_TIMEOUT_SEC           60
#endif

#define JSON_BUFFER_SIZE                 1280
#define HEARTBEAT_INTERVAL_MS            1000
#define TCP_POLL_INTERVAL_MS             200

#endif /* APP_GLOBAL_CONFIG_H */
