#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <math.h>

#include "app.h"
#include "app_config.h"
#include "app_events.h"
#include "high_g.h"
#include "imu.h"
#include "pmic.h"
#include "led.h"
#include "buttons.h"
#include "magnetometer.h"
#include "wifi_scan.h"
#include "cellular.h"
#include "ekf_fusion.h"
#include "crypto_layer.h"

LOG_MODULE_REGISTER(app_asset_tracker);

#define DEG_TO_RAD_F (3.14159265358979323846f / 180.0f)

static struct k_work_delayable telemetry_work;
static struct high_g_data motion_data;
static struct pmic_battery_data batt_data;
static struct mag_sensor_data mag_data;
static struct wifi_scan_data wifi_data;
static struct cellular_signal_info cell_info;
static struct cellular_network_metadata cell_meta;
static struct cellular_neighbor_scan cell_neighbors;
static struct ekf_state ekf_filter;
static int64_t last_fusion_ms = 0;

static void telemetry_work_handler(struct k_work *work)
{
    ARG_UNUSED(work);

    LOG_INF("Sampling Cellular, Wi-Fi LBS, Magnetometer, Motion, IMU, EKF Fusion & Battery...");

    int err = cellular_modem_get_signal_info(&cell_info);
    if (err == 0 && cell_info.valid) {
        LOG_INF("[CELLULAR] RSRP: %d dBm | RSRQ: %d dB | SNR: %d dB | Cell ID: 0x%08X",
                cell_info.rsrp_dbm, cell_info.rsrq_db, cell_info.snr_db, cell_info.cell_id);
    }
    (void)cellular_modem_get_network_metadata(&cell_meta);
    (void)cellular_modem_scan_neighbor_cells(&cell_neighbors);

    /* Passive 2.4 / 5 GHz Wi-Fi LBS BSSID scan followed by immediate companion IC sleep */
    if (wifi_scan_trigger() == 0) {
        err = wifi_scan_get_results(&wifi_data);
        if (err == 0 && wifi_data.valid && wifi_data.ap_count > 0U) {
            LOG_INF("[WIFI LBS] Discovered %u APs | Strongest: '%s' (%d dBm, Ch %u)",
                    wifi_data.ap_count,
                    wifi_data.results[0].ssid[0] ? wifi_data.results[0].ssid : "<Hidden>",
                    wifi_data.results[0].rssi_dbm,
                    wifi_data.results[0].channel);
        }
    }
    (void)wifi_scan_sleep();

    /* Read 3-Axis Magnetometer & suspend */
    err = mag_sensor_read(&mag_data);
    if (err == 0 && mag_data.valid) {
        LOG_INF("[MAG] Bx: %.1f | By: %.1f | Bz: %.1f uT | |B|: %.1f uT | Heading: %.1f deg",
                (double)mag_data.mag_x_ut, (double)mag_data.mag_y_ut, (double)mag_data.mag_z_ut,
                (double)mag_data.magnitude_ut, (double)mag_data.heading_deg);
    } else {
        LOG_ERR("Failed to read Magnetometer (err: %d)", err);
    }
    (void)mag_sensor_sleep();

    /* Read Shock / Impact Accelerometer & suspend */
    err = high_g_read(&motion_data);
    if (err == 0 && motion_data.valid) {
        LOG_INF("[MOTION] |a|: %.2f g | Peak: %.2f g | Ax: %.2f | Ay: %.2f | Az: %.2f",
                (double)motion_data.magnitude, (double)motion_data.peak_g,
                (double)motion_data.accel_x, (double)motion_data.accel_y, (double)motion_data.accel_z);
        if (!motion_data.impact_detected) {
            led_set_pattern(LED_PATTERN_BREATHE, 0, 255, 0);
        }
    } else {
        LOG_ERR("Failed to read motion sensor (err: %d)", err);
    }
    (void)high_g_sleep();

    /* Read 6-Axis IMU & run 9-DOF EKF Fusion step */
    double accel_ms2[3] = {0.0, 0.0, 9.80665};
    double gyro_dps[3] = {0.0, 0.0, 0.0};
    if (imu_read(accel_ms2, gyro_dps) == 0) {
        int64_t now = k_uptime_get();
        float dt = (last_fusion_ms > 0) ? ((float)(now - last_fusion_ms) / 1000.0f) : 0.1f;
        if (dt <= 0.0f || dt > 1.0f) {
            dt = 0.1f;
        }
        last_fusion_ms = now;

        ekf_fusion_predict(&ekf_filter,
                           (float)gyro_dps[0] * DEG_TO_RAD_F,
                           (float)gyro_dps[1] * DEG_TO_RAD_F,
                           (float)gyro_dps[2] * DEG_TO_RAD_F,
                           dt);
        ekf_fusion_update(&ekf_filter,
                          (float)accel_ms2[0], (float)accel_ms2[1], (float)accel_ms2[2],
                          mag_data.mag_x_ut, mag_data.mag_y_ut, mag_data.mag_z_ut);
    }
    (void)imu_sleep();

    float r = 0.0f, p = 0.0f, y = 0.0f;
    (void)ekf_fusion_get_orientation(&ekf_filter, &r, &p, &y);
    LOG_INF("[EKF 9-DOF] Roll: %.2f deg | Pitch: %.2f deg | Yaw: %.2f deg",
            (double)r, (double)p, (double)y);

    /* Read PMIC & Battery metrics */
    err = pmic_read(&batt_data);
    if (err == 0 && batt_data.valid) {
        LOG_INF("[BATTERY] V: %u mV | SoC: %.1f%% | I: %d mA | P: %.2f mW | Rem: %u mAh",
                batt_data.voltage_mv, (double)batt_data.soc_percent, batt_data.current_ma,
                (double)batt_data.power_mw, batt_data.remaining_capacity_mah);
    } else {
        LOG_ERR("Failed to read PMIC Fuel Gauge (err: %d)", err);
    }
    (void)pmic_sleep();

    k_work_reschedule(&telemetry_work, K_SECONDS(TELEMETRY_PUBLISH_INTERVAL_SEC));
}

static bool asset_tracker_event_handler(const struct app_event_header *aeh)
{
    if (is_app_button_event(aeh)) {
        const struct app_button_event *ev = cast_app_button_event(aeh);
        if (ev->action == APP_BTN_ACTION_SINGLE_CLICK) {
            LOG_INF("User button %u pressed -> triggering immediate telemetry sample.", ev->button_id + 1U);
            k_work_reschedule(&telemetry_work, K_NO_WAIT);
        }
        return false;
    }

    if (is_app_sensor_alert_event(aeh)) {
        const struct app_sensor_alert_event *ev = cast_app_sensor_alert_event(aeh);
        if (ev->type == APP_ALERT_HIGH_G_IMPACT) {
            LOG_WRN("High-G Impact Event received (%.2f g) -> flashing red alert LED!", (double)ev->value);
            led_set_pattern(LED_PATTERN_BLINK_FAST, 255, 0, 0);
        } else if (ev->type == APP_ALERT_MAGNETIC_TAMPER) {
            LOG_WRN("Magnetic Tamper Event received (%.1f uT)!", (double)ev->value);
            led_set_pattern(LED_PATTERN_BLINK_FAST, 255, 128, 0);
        } else if (ev->type == APP_ALERT_LOW_BATTERY) {
            LOG_WRN("Low Battery Event received (%.1f%% SoC)!", (double)ev->value);
        }
        return false;
    }

    return false;
}

APP_EVENT_LISTENER(app_asset_tracker, asset_tracker_event_handler);
APP_EVENT_SUBSCRIBE(app_asset_tracker, app_button_event);
APP_EVENT_SUBSCRIBE(app_asset_tracker, app_sensor_alert_event);

int app_init(void)
{
    LOG_INF("Initializing Asset Tracker Profile...");

    (void)ekf_fusion_init(&ekf_filter);
    (void)crypto_layer_init();
    (void)cellular_modem_init();
    (void)cellular_modem_set_psm_edrx(true, 86400, true);
    (void)cellular_modem_connect(CELLULAR_MODE_LTE_M);
    (void)wifi_scan_init();
    (void)mag_sensor_init();
    (void)imu_init();
    (void)high_g_init();
    (void)pmic_init();
    (void)buttons_driver_init();
    (void)led_driver_init();

    led_set_pattern(LED_PATTERN_BREATHE, 0, 255, 0);
    last_fusion_ms = k_uptime_get();

    k_work_init_delayable(&telemetry_work, telemetry_work_handler);
    return 0;
}

void app_run(void)
{
    LOG_INF("Running Asset Tracker...");
    k_work_reschedule(&telemetry_work, K_NO_WAIT);

    while (1) {
        k_sleep(K_FOREVER);
    }
}
