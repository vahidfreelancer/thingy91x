#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <errno.h>

#include "app.h"
#include "app_config.h"
#include "app_events.h"
#include "environment.h"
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

LOG_MODULE_REGISTER(app_hw_test);

#define INACTIVITY_TIMEOUT_MS  ((int64_t)INACTIVITY_TIMEOUT_SEC * 1000LL)
#define ALTITUDE_EMA_ALPHA     0.15f
#define DEG_TO_RAD_F           (3.14159265358979323846f / 180.0f)

static struct k_work_delayable heartbeat_work;
static struct k_work_delayable tcp_service_work;
static struct k_work_q app_work_q;
static K_THREAD_STACK_DEFINE(app_work_q_stack, APP_MAIN_THREAD_STACK_SIZE);

static int client_fd = -1;
static bool socket_active = false;
static bool connecting_requested = false;
static uint32_t connect_attempts = 0;
static int64_t last_activity_timestamp = 0;
static int64_t last_ekf_timestamp = 0;
static bool is_deep_sleep_active = false;

/* Cached telemetry structures */
static struct env_sensor_data env_data;
static struct high_g_data motion_data;
static struct pmic_battery_data batt_data;
static struct mag_sensor_data mag_data;
static struct wifi_scan_data wifi_data;
static struct cellular_signal_info cell_info;
static struct cellular_network_metadata cell_meta;
static struct cellular_neighbor_scan cell_neighbors;
static struct ekf_state ekf_filter;

static float altitude_raw_m = 0.0f;
static float altitude_filtered_m = 0.0f;
static bool altitude_filter_initialized = false;

enum hw_test_led_state {
    HW_STATE_IDLE_DISCONNECTED = 0,
    HW_STATE_CONNECTING_TCP,
    HW_STATE_SOCKET_CONNECTED,
    HW_STATE_PROCESSING_COMMAND,
    HW_STATE_ERROR_DISCONNECTED,
    HW_STATE_DEEP_SLEEP
};

static enum hw_test_led_state current_led_state = HW_STATE_IDLE_DISCONNECTED;

static const char *const led_state_names[] = {
    "IDLE_DISCONNECTED (Green Breathing)",
    "CONNECTING_TCP (Blue Blinking)",
    "SOCKET_CONNECTED (Solid Cyan Glow)",
    "PROCESSING_COMMAND (Magenta Flashes)",
    "ERROR_DISCONNECTED (Red Pulse)",
    "DEEP_SLEEP (LED OFF)"
};

static void set_hw_test_led_state(enum hw_test_led_state state)
{
    current_led_state = state;
    switch (state) {
    case HW_STATE_IDLE_DISCONNECTED:
        LOG_INF("[LED STATE] IDLE_DISCONNECTED -> Green Breathing (R:0, G:255, B:0)");
        led_set_pattern(LED_PATTERN_BREATHE, 0, 255, 0);
        break;
    case HW_STATE_CONNECTING_TCP:
        LOG_INF("[LED STATE] CONNECTING_TCP -> Fast Blue Blinking (R:0, G:128, B:255)");
        led_set_pattern(LED_PATTERN_BLINK_FAST, 0, 128, 255);
        break;
    case HW_STATE_SOCKET_CONNECTED:
        LOG_INF("[LED STATE] SOCKET_CONNECTED -> Solid Cyan Glow (R:0, G:255, B:255)");
        led_set_pattern(LED_PATTERN_SOLID, 0, 255, 255);
        break;
    case HW_STATE_PROCESSING_COMMAND:
        LOG_INF("[LED STATE] PROCESSING_COMMAND -> Fast Magenta Flashes (R:255, G:0, B:255)");
        led_set_pattern(LED_PATTERN_BLINK_FAST, 255, 0, 255);
        break;
    case HW_STATE_ERROR_DISCONNECTED:
        LOG_INF("[LED STATE] ERROR_DISCONNECTED -> Slow Red Pulse (R:255, G:0, B:0)");
        led_set_pattern(LED_PATTERN_BLINK_SLOW, 255, 0, 0);
        break;
    case HW_STATE_DEEP_SLEEP:
        LOG_INF("[LED STATE] DEEP_SLEEP -> LED OFF (System Suspend)");
        led_off();
        break;
    }
}

static void calculate_filtered_altitude(float pressure_hpa)
{
    if (pressure_hpa <= 0.0f) {
        return;
    }

    /* International Barometric Formula: h = 44330.77 * (1 - (P / 1013.25)^0.190295) */
    altitude_raw_m = 44330.77f * (1.0f - powf(pressure_hpa / 1013.25f, 0.190295f));

    if (!altitude_filter_initialized) {
        altitude_filtered_m = altitude_raw_m;
        altitude_filter_initialized = true;
    } else {
        altitude_filtered_m = (ALTITUDE_EMA_ALPHA * altitude_raw_m) +
                              ((1.0f - ALTITUDE_EMA_ALPHA) * altitude_filtered_m);
    }
}

static void refresh_ekf_orientation(void)
{
    double accel_ms2[3] = {0.0, 0.0, 9.80665};
    double gyro_dps[3] = {0.0, 0.0, 0.0};

    int64_t now = k_uptime_get();
    float dt = (last_ekf_timestamp > 0) ? ((float)(now - last_ekf_timestamp) / 1000.0f) : 0.1f;
    if (dt <= 0.0f || dt > 1.0f) {
        dt = 0.1f;
    }
    last_ekf_timestamp = now;

    (void)imu_read(accel_ms2, gyro_dps);
    (void)mag_sensor_read(&mag_data);

    ekf_fusion_predict(&ekf_filter,
                       (float)gyro_dps[0] * DEG_TO_RAD_F,
                       (float)gyro_dps[1] * DEG_TO_RAD_F,
                       (float)gyro_dps[2] * DEG_TO_RAD_F,
                       dt);

    ekf_fusion_update(&ekf_filter,
                      (float)accel_ms2[0], (float)accel_ms2[1], (float)accel_ms2[2],
                      mag_data.mag_x_ut, mag_data.mag_y_ut, mag_data.mag_z_ut);
}

static void enter_deep_sleep(void)
{
    LOG_INF("[INACTIVITY TIMEOUT] No commands for >%ds. Entering DEEP SLEEP (press BUTTON1 to wake).",
            INACTIVITY_TIMEOUT_SEC);

    if (client_fd >= 0) {
        (void)zsock_close(client_fd);
        client_fd = -1;
    }
    socket_active = false;
    connecting_requested = false;
    is_deep_sleep_active = true;

    k_work_cancel_delayable(&tcp_service_work);
    k_work_cancel_delayable(&heartbeat_work);

    /* Power down all onboard sensors, radios, and LEDs per GEMINI.md power policy */
    (void)env_sensor_sleep();
    (void)high_g_sleep();
    (void)imu_sleep();
    (void)mag_sensor_sleep();
    (void)wifi_scan_sleep();
    (void)cellular_modem_sleep();
    (void)pmic_sleep();
    set_hw_test_led_state(HW_STATE_DEEP_SLEEP);

    app_events_publish_network(APP_NET_TCP_DISCONNECTED, 0);
}

static void process_json_command(const char *cmd_json, char *resp_buf, size_t max_len)
{
    if (!cmd_json || !resp_buf || max_len == 0U) {
        return;
    }

    last_activity_timestamp = k_uptime_get();
    set_hw_test_led_state(HW_STATE_PROCESSING_COMMAND);

    LOG_INF("[TCP RECV %s:%d] Command: %s", SERVER_HOST, SERVER_PORT, cmd_json);

    if (strstr(cmd_json, "PING")) {
        snprintf(resp_buf, max_len,
            "{\"status\":\"SUCCESS\",\"cmd\":\"PING\",\"board\":\"Thingy:91 X PCA20065\","
            "\"uptime_sec\":%u,\"units\":{\"uptime\":\"sec\"}}\n",
            (unsigned int)(k_uptime_get() / 1000));
    } else if (strstr(cmd_json, "GET_ENV_DATA")) {
        (void)env_sensor_read(&env_data);
        calculate_filtered_altitude(env_data.pressure);

        int32_t raw_temp_adc = (int32_t)(env_data.temperature * 100.0f);
        uint32_t raw_press_pa = (uint32_t)(env_data.pressure * 100.0f);
        uint32_t raw_gas_ohm = (uint32_t)env_data.gas_resistance;

        snprintf(resp_buf, max_len,
            "{\"status\":\"SUCCESS\",\"cmd\":\"GET_ENV_DATA\",\"data\":{"
            "\"temperature\":{\"raw_adc\":%d,\"calculated\":%.2f,\"unit\":\"degC\"},"
            "\"humidity\":{\"raw_adc\":%u,\"calculated\":%.2f,\"unit\":\"%%RH\"},"
            "\"pressure\":{\"raw_pa\":%u,\"calculated\":%.2f,\"unit\":\"hPa\"},"
            "\"altitude\":{\"calculated_m\":%.2f,\"filtered_m\":%.2f,\"unit\":\"m\"},"
            "\"gas_resistance\":{\"raw_ohm\":%u,\"calculated\":%.0f,\"unit\":\"Ohm\"},"
            "\"iaq_index\":{\"calculated\":%u,\"unit\":\"IAQ_0_500\"}"
            "}}\n",
            raw_temp_adc, (double)env_data.temperature,
            (unsigned int)(env_data.humidity * 10.0f), (double)env_data.humidity,
            raw_press_pa, (double)env_data.pressure,
            (double)altitude_raw_m, (double)altitude_filtered_m,
            raw_gas_ohm, (double)env_data.gas_resistance,
            env_data.iaq_index);
    } else if (strstr(cmd_json, "GET_MOTION_DATA")) {
        (void)high_g_read(&motion_data);
        int16_t raw_ax = (int16_t)(motion_data.accel_x * 1000.0f);
        int16_t raw_ay = (int16_t)(motion_data.accel_y * 1000.0f);
        int16_t raw_az = (int16_t)(motion_data.accel_z * 1000.0f);

        snprintf(resp_buf, max_len,
            "{\"status\":\"SUCCESS\",\"cmd\":\"GET_MOTION_DATA\",\"data\":{"
            "\"accel_x\":{\"raw_lsb\":%d,\"calculated_g\":%.2f,\"calculated_ms2\":%.2f,\"unit\":\"g\"},"
            "\"accel_y\":{\"raw_lsb\":%d,\"calculated_g\":%.2f,\"calculated_ms2\":%.2f,\"unit\":\"g\"},"
            "\"accel_z\":{\"raw_lsb\":%d,\"calculated_g\":%.2f,\"calculated_ms2\":%.2f,\"unit\":\"g\"},"
            "\"magnitude\":{\"calculated_g\":%.2f,\"unit\":\"g\"},"
            "\"peak_hold\":{\"calculated_g\":%.2f,\"unit\":\"g\"},"
            "\"impact_detected\":%s,\"freefall_detected\":%s"
            "}}\n",
            raw_ax, (double)motion_data.accel_x, (double)(motion_data.accel_x * 9.80665f),
            raw_ay, (double)motion_data.accel_y, (double)(motion_data.accel_y * 9.80665f),
            raw_az, (double)motion_data.accel_z, (double)(motion_data.accel_z * 9.80665f),
            (double)motion_data.magnitude, (double)motion_data.peak_g,
            motion_data.impact_detected ? "true" : "false",
            motion_data.freefall_detected ? "true" : "false");
    } else if (strstr(cmd_json, "GET_MAG_DATA")) {
        (void)mag_sensor_read(&mag_data);
        int32_t raw_mx = (int32_t)(mag_data.mag_x_ut * 10.0f);
        int32_t raw_my = (int32_t)(mag_data.mag_y_ut * 10.0f);
        int32_t raw_mz = (int32_t)(mag_data.mag_z_ut * 10.0f);

        snprintf(resp_buf, max_len,
            "{\"status\":\"SUCCESS\",\"cmd\":\"GET_MAG_DATA\",\"data\":{"
            "\"mag_x\":{\"raw_lsb\":%d,\"calculated_ut\":%.2f,\"unit\":\"uT\"},"
            "\"mag_y\":{\"raw_lsb\":%d,\"calculated_ut\":%.2f,\"unit\":\"uT\"},"
            "\"mag_z\":{\"raw_lsb\":%d,\"calculated_ut\":%.2f,\"unit\":\"uT\"},"
            "\"magnitude\":{\"calculated_ut\":%.2f,\"unit\":\"uT\"},"
            "\"compass_heading\":{\"calculated_deg\":%.2f,\"unit\":\"deg\"},"
            "\"tamper_detected\":%s"
            "}}\n",
            raw_mx, (double)mag_data.mag_x_ut,
            raw_my, (double)mag_data.mag_y_ut,
            raw_mz, (double)mag_data.mag_z_ut,
            (double)mag_data.magnitude_ut, (double)mag_data.heading_deg,
            mag_data.tamper_detected ? "true" : "false");
    } else if (strstr(cmd_json, "GET_EKF_FUSION")) {
        refresh_ekf_orientation();
        float r = 0.0f, p = 0.0f, y = 0.0f;
        (void)ekf_fusion_get_orientation(&ekf_filter, &r, &p, &y);

        snprintf(resp_buf, max_len,
            "{\"status\":\"SUCCESS\",\"cmd\":\"GET_EKF_FUSION\",\"data\":{"
            "\"quaternion\":{\"q0\":%.4f,\"q1\":%.4f,\"q2\":%.4f,\"q3\":%.4f},"
            "\"fused_roll\":{\"calculated\":%.2f,\"unit\":\"deg\"},"
            "\"fused_pitch\":{\"calculated\":%.2f,\"unit\":\"deg\"},"
            "\"fused_yaw_heading\":{\"calculated\":%.2f,\"unit\":\"deg\"},"
            "\"gyro_bias\":{\"bx\":%.4f,\"by\":%.4f,\"bz\":%.4f,\"unit\":\"rad/s\"}"
            "}}\n",
            (double)ekf_filter.q[0], (double)ekf_filter.q[1],
            (double)ekf_filter.q[2], (double)ekf_filter.q[3],
            (double)r, (double)p, (double)y,
            (double)ekf_filter.gyro_bias[0], (double)ekf_filter.gyro_bias[1], (double)ekf_filter.gyro_bias[2]);
    } else if (strstr(cmd_json, "GET_BATTERY_DATA")) {
        (void)pmic_read(&batt_data);

        snprintf(resp_buf, max_len,
            "{\"status\":\"SUCCESS\",\"cmd\":\"GET_BATTERY_DATA\",\"data\":{"
            "\"voltage\":{\"raw_mv\":%u,\"calculated_v\":%.3f,\"unit\":\"mV\"},"
            "\"current\":{\"raw_ma\":%d,\"calculated_ma\":%d,\"unit\":\"mA\"},"
            "\"power\":{\"calculated_mw\":%.2f,\"unit\":\"mW\"},"
            "\"state_of_charge\":{\"calculated_pct\":%.1f,\"unit\":\"%%\"},"
            "\"remaining_capacity\":{\"calculated_mah\":%u,\"unit\":\"mAh\"},"
            "\"low_battery_alert\":%s"
            "}}\n",
            batt_data.voltage_mv, (double)(batt_data.voltage_mv / 1000.0f),
            batt_data.current_ma, batt_data.current_ma,
            (double)batt_data.power_mw, (double)batt_data.soc_percent,
            batt_data.remaining_capacity_mah,
            batt_data.low_battery_alert ? "true" : "false");
    } else if (strstr(cmd_json, "GET_WIFI_SCAN")) {
        (void)wifi_scan_trigger();
        (void)wifi_scan_get_results(&wifi_data);

        if (wifi_data.ap_count == 0U) {
            snprintf(resp_buf, max_len,
                "{\"status\":\"SUCCESS\",\"cmd\":\"GET_WIFI_SCAN\",\"data\":{"
                "\"ap_count\":0,\"message\":\"No Wi-Fi SSIDs in range\""
                "}}\n");
        } else {
            char ap_list_buf[768] = "";
            size_t offset = 0U;
            for (uint32_t i = 0U; i < wifi_data.ap_count && i < 5U; i++) {
                if (offset + 1U >= sizeof(ap_list_buf)) {
                    break;
                }
                size_t rem = sizeof(ap_list_buf) - offset;
                int written = snprintf(ap_list_buf + offset, rem,
                    "%s\"ap_%u\":{\"ssid\":\"%s\",\"bssid\":\"%02X:%02X:%02X:%02X:%02X:%02X\","
                    "\"rssi\":%d,\"unit\":\"dBm\",\"channel\":%u,\"band\":\"%s\"}",
                    (i > 0U) ? "," : "", i + 1U,
                    wifi_data.results[i].ssid,
                    wifi_data.results[i].bssid[0], wifi_data.results[i].bssid[1], wifi_data.results[i].bssid[2],
                    wifi_data.results[i].bssid[3], wifi_data.results[i].bssid[4], wifi_data.results[i].bssid[5],
                    wifi_data.results[i].rssi_dbm, wifi_data.results[i].channel,
                    (wifi_data.results[i].band == 1U) ? "5GHz" : "2.4GHz");
                if (written < 0) {
                    break;
                }
                offset += ((size_t)written < rem) ? (size_t)written : (rem - 1U);
            }
            snprintf(resp_buf, max_len,
                "{\"status\":\"SUCCESS\",\"cmd\":\"GET_WIFI_SCAN\",\"data\":{"
                "\"ap_count\":%u,%s"
                "}}\n",
                wifi_data.ap_count, ap_list_buf);
        }
    } else if (strstr(cmd_json, "GET_CELLULAR_INFO")) {
        (void)cellular_modem_get_signal_info(&cell_info);
        (void)cellular_modem_get_network_metadata(&cell_meta);
        (void)cellular_modem_scan_neighbor_cells(&cell_neighbors);

        snprintf(resp_buf, max_len,
            "{\"status\":\"SUCCESS\",\"cmd\":\"GET_CELLULAR_INFO\",\"data\":{"
            "\"signal\":{\"rsrp\":%d,\"unit_rsrp\":\"dBm\",\"rsrq\":%d,\"unit_rsrq\":\"dB\","
            "\"snr\":%d,\"unit_snr\":\"dB\",\"cell_id\":\"0x%08X\"},"
            "\"network\":{\"operator\":\"%s\",\"rat\":\"%s\",\"band\":%u,\"tac\":%u,\"ip\":\"%s\"},"
            "\"neighbors\":{\"station_count\":%u,\"station_1_cell_id\":\"0x%08X\","
            "\"station_1_rsrp\":%d,\"unit_rsrp\":\"dBm\"}"
            "}}\n",
            cell_info.rsrp_dbm, cell_info.rsrq_db, cell_info.snr_db, cell_info.cell_id,
            cell_meta.operator_name, cell_meta.rat_name, cell_meta.band_number, cell_meta.tac, cell_meta.ip_address,
            cell_neighbors.station_count, cell_neighbors.stations[0].cell_id, cell_neighbors.stations[0].rsrp_dbm);
    } else if (strstr(cmd_json, "GET_CRYPTO_TEST")) {
        struct crypto_chacha20_diag crypto_diag = {0};
        int c_err = crypto_chacha20_selftest(&crypto_diag);

        snprintf(resp_buf, max_len,
            "{\"status\":\"%s\",\"cmd\":\"GET_CRYPTO_TEST\",\"data\":{"
            "\"cipher\":\"ChaCha20-256\",\"key_bits\":256,\"nonce_bits\":96,"
            "\"hw_accelerator\":\"%s\","
            "\"kat_passed\":%s,\"inplace_passed\":%s,\"packet_framing_passed\":%s,"
            "\"elapsed_us\":%u"
            "}}\n",
            (c_err == 0) ? "SUCCESS" : "ERROR",
            crypto_diag.hw_cc310_active ? "nRF9151_CryptoCell-310" : "PSA_Software",
            crypto_diag.kat_passed ? "true" : "false",
            crypto_diag.inplace_passed ? "true" : "false",
            crypto_diag.packet_passed ? "true" : "false",
            crypto_diag.elapsed_us);
    } else {
        /* Refresh all sensors before serializing combined summary */
        (void)env_sensor_read(&env_data);
        calculate_filtered_altitude(env_data.pressure);
        (void)high_g_read(&motion_data);
        (void)mag_sensor_read(&mag_data);
        (void)pmic_read(&batt_data);
        (void)cellular_modem_get_signal_info(&cell_info);

        snprintf(resp_buf, max_len,
            "{\"status\":\"SUCCESS\",\"cmd\":\"GET_ALL_SENSORS\",\"data\":{"
            "\"env\":{\"temp_degC\":%.2f,\"humidity_pct\":%.2f,\"press_hpa\":%.2f,\"alt_filtered_m\":%.2f},"
            "\"motion\":{\"mag_g\":%.2f,\"peak_g\":%.2f},"
            "\"mag\":{\"mag_ut\":%.2f,\"heading_deg\":%.2f},"
            "\"battery\":{\"v_mv\":%u,\"soc_pct\":%.1f},"
            "\"cellular\":{\"rsrp_dbm\":%d,\"cell_id\":\"0x%08X\"}"
            "}}\n",
            (double)env_data.temperature, (double)env_data.humidity,
            (double)env_data.pressure, (double)altitude_filtered_m,
            (double)motion_data.magnitude, (double)motion_data.peak_g,
            (double)mag_data.magnitude_ut, (double)mag_data.heading_deg,
            batt_data.voltage_mv, (double)batt_data.soc_percent,
            cell_info.rsrp_dbm, cell_info.cell_id);
    }

    size_t resp_len = strlen(resp_buf);
    LOG_INF("[TCP SEND %s:%d] Response (%u bytes): %s",
            SERVER_HOST, SERVER_PORT, (unsigned int)resp_len, resp_buf);

    if (client_fd >= 0) {
        int sent = zsock_send(client_fd, resp_buf, resp_len, 0);
        if (sent < 0) {
            LOG_ERR("[TCP ERROR] zsock_send failed (errno: %d)", errno);
        }
    }

    set_hw_test_led_state(HW_STATE_SOCKET_CONNECTED);
}

static int open_real_tcp_socket(void)
{
    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(SERVER_PORT);

    /* Direct IPv4 connection (skip DNS when SERVER_HOST is already an IPv4 literal) */
    if (zsock_inet_pton(AF_INET, SERVER_HOST, &server_addr.sin_addr) == 1) {
        LOG_INF("[TCP] Using direct IPv4 target %s:%d (DNS bypassed).", SERVER_HOST, SERVER_PORT);
    } else {
        LOG_INF("[DNS] Resolving '%s' port %d...", SERVER_HOST, SERVER_PORT);

        struct zsock_addrinfo hints = {
            .ai_family = AF_INET,
            .ai_socktype = SOCK_STREAM,
        };
        struct zsock_addrinfo *res = NULL;
        char port_str[8];
        snprintf(port_str, sizeof(port_str), "%d", SERVER_PORT);

        int err = zsock_getaddrinfo(SERVER_HOST, port_str, &hints, &res);
        if (err == 0 && res) {
            struct sockaddr_in *in = (struct sockaddr_in *)res->ai_addr;
            server_addr.sin_addr = in->sin_addr;
            zsock_freeaddrinfo(res);
            LOG_INF("[DNS] Resolved '%s' via DNS.", SERVER_HOST);
        } else {
            LOG_WRN("[DNS] getaddrinfo returned %d; falling back to %s", err, SERVER_FALLBACK_IP);
            if (zsock_inet_pton(AF_INET, SERVER_FALLBACK_IP, &server_addr.sin_addr) != 1) {
                return -EINVAL;
            }
        }
    }

    int fd = zsock_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        int sock_err = (errno > 0) ? -errno : -EIO;
        LOG_ERR("[TCP ERROR] zsock_socket failed (err: %d)", sock_err);
        return sock_err;
    }

    struct timeval timeout = {
        .tv_sec = 5,
        .tv_usec = 0,
    };
    (void)zsock_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    (void)zsock_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    LOG_INF("[TCP CONNECT] Connecting fd=%d to %s:%d...", fd, SERVER_HOST, SERVER_PORT);
    int err = zsock_connect(fd, (struct sockaddr *)&server_addr, sizeof(server_addr));
    if (err < 0) {
        int conn_err = (errno > 0) ? -errno : -ECONNREFUSED;
        LOG_ERR("[TCP ERROR] zsock_connect to %s:%d failed (err: %d)", SERVER_HOST, SERVER_PORT, conn_err);
        (void)zsock_close(fd);
        return conn_err;
    }

    LOG_INF("[TCP SUCCESS] Connected to %s:%d (fd=%d)", SERVER_HOST, SERVER_PORT, fd);
    return fd;
}

static void tcp_service_work_handler(struct k_work *work)
{
    ARG_UNUSED(work);

    if (is_deep_sleep_active) {
        return;
    }

    if (connecting_requested) {
        if (client_fd >= 0) {
            (void)zsock_close(client_fd);
            client_fd = -1;
            socket_active = false;
        }

        connect_attempts++;
        LOG_INF("[TCP CONNECTING #%u] Opening cellular socket to %s:%d...",
                connect_attempts, SERVER_HOST, SERVER_PORT);

        int fd = open_real_tcp_socket();
        connecting_requested = false;

        if (fd >= 0) {
            client_fd = fd;
            socket_active = true;
            last_activity_timestamp = k_uptime_get();
            set_hw_test_led_state(HW_STATE_SOCKET_CONNECTED);
            app_events_publish_network(APP_NET_TCP_CONNECTED, fd);
        } else {
            client_fd = -1;
            socket_active = false;
            set_hw_test_led_state(HW_STATE_ERROR_DISCONNECTED);
            app_events_publish_network(APP_NET_TCP_DISCONNECTED, fd);
            return;
        }
    }

    if (socket_active && client_fd >= 0) {
        static char rx_buf[512];
        static char json_resp[JSON_BUFFER_SIZE];

        int recved = zsock_recv(client_fd, rx_buf, sizeof(rx_buf) - 1U, ZSOCK_MSG_DONTWAIT);
        if (recved > 0) {
            rx_buf[recved] = '\0';
            process_json_command(rx_buf, json_resp, sizeof(json_resp));
        } else if (recved == 0 || (recved < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            int err_code = (recved == 0) ? 0 : errno;
            LOG_WRN("[TCP DISCONNECT] Remote peer closed socket (err: %d)", err_code);
            (void)zsock_close(client_fd);
            client_fd = -1;
            socket_active = false;
            set_hw_test_led_state(HW_STATE_ERROR_DISCONNECTED);
            app_events_publish_network(APP_NET_TCP_DISCONNECTED, err_code);
            return;
        }

        k_work_reschedule_for_queue(&app_work_q, &tcp_service_work, K_MSEC(TCP_POLL_INTERVAL_MS));
    }
}

static void heartbeat_work_handler(struct k_work *work)
{
    ARG_UNUSED(work);

    if (is_deep_sleep_active) {
        return;
    }

    static uint32_t heartbeat_cnt = 0;
    static bool reg_diag_logged = false;
    heartbeat_cnt++;

    (void)cellular_modem_get_signal_info(&cell_info);
    (void)cellular_modem_get_network_metadata(&cell_meta);

    const char *op_name = (cell_meta.operator_name[0] != '\0') ? cell_meta.operator_name : "Searching...";
    const char *ip_addr = (cell_meta.ip_address[0] != '\0') ? cell_meta.ip_address : "0.0.0.0";

    /* Periodic AT registration diagnostics while searching (5s, then every 15s) and once on attach */
    if (!cell_info.registered) {
        reg_diag_logged = false;
        if (heartbeat_cnt == 5U || (heartbeat_cnt > 5U && (heartbeat_cnt % 15U) == 0U)) {
            (void)cellular_modem_log_diagnostics();
        }
    } else if (!reg_diag_logged) {
        reg_diag_logged = true;
        LOG_INF("[CELLULAR READY] Registered on %s | Operator: %s | RSRP: %d dBm | IP: %s",
                cell_meta.rat_name, op_name, cell_info.rsrp_dbm, ip_addr);
        (void)cellular_modem_log_diagnostics();
    }

    int64_t idle_duration_ms = k_uptime_get() - last_activity_timestamp;
    uint32_t seconds_until_sleep = (idle_duration_ms >= INACTIVITY_TIMEOUT_MS) ? 0U :
        (uint32_t)((INACTIVITY_TIMEOUT_MS - idle_duration_ms) / 1000LL);

    LOG_INF("[HEARTBEAT #%u] Uptime: %us | LED State: %s | Idle: %us (Sleep in %us) | LTE[%s]: %d dBm (%s) | IP: %s",
            heartbeat_cnt, (unsigned int)(k_uptime_get() / 1000),
            led_state_names[current_led_state],
            (unsigned int)(idle_duration_ms / 1000LL), seconds_until_sleep,
            cell_meta.rat_name, cell_info.rsrp_dbm, op_name, ip_addr);

    if (idle_duration_ms >= INACTIVITY_TIMEOUT_MS) {
        enter_deep_sleep();
        return;
    }

    k_work_reschedule(&heartbeat_work, K_MSEC(HEARTBEAT_INTERVAL_MS));
}

static bool hw_test_event_handler(const struct app_event_header *aeh)
{
    if (is_app_button_event(aeh)) {
        const struct app_button_event *ev = cast_app_button_event(aeh);
        if (ev->action != APP_BTN_ACTION_SINGLE_CLICK) {
            return false;
        }

        const char *btn_name = (ev->button_id == 0U) ? "BUTTON1" : "BUTTON2";

        if (is_deep_sleep_active) {
            LOG_INF("[USER ACTION] %s Pressed! Waking system from DEEP SLEEP...", btn_name);
            is_deep_sleep_active = false;
            (void)cellular_modem_connect(CELLULAR_MODE_AUTO);
            k_work_reschedule(&heartbeat_work, K_NO_WAIT);
        } else {
            LOG_INF("[USER ACTION] %s Pressed! Initiating TCP connection to %s:%d...",
                    btn_name, SERVER_HOST, SERVER_PORT);
        }

        last_activity_timestamp = k_uptime_get();
        set_hw_test_led_state(HW_STATE_CONNECTING_TCP);
        connecting_requested = true;
        k_work_reschedule_for_queue(&app_work_q, &tcp_service_work, K_NO_WAIT);
        return false;
    }

    return false;
}

APP_EVENT_LISTENER(app_hw_test, hw_test_event_handler);
APP_EVENT_SUBSCRIBE(app_hw_test, app_button_event);

int app_init(void)
{
    LOG_INF("Initializing Hardware Diagnostic & Command Responsive Profile (APP_PROFILE_HW_TEST)");
    LOG_INF("Target Server: %s:%d | Inactivity Deep-Sleep: %d s",
            SERVER_HOST, SERVER_PORT, INACTIVITY_TIMEOUT_SEC);

    (void)env_sensor_init();
    (void)high_g_init();
    (void)imu_init();
    (void)pmic_init();
    (void)led_driver_init();
    (void)buttons_driver_init();
    (void)mag_sensor_init();
    (void)wifi_scan_init();
    (void)cellular_modem_init();
    (void)cellular_modem_connect(CELLULAR_MODE_AUTO);
    (void)ekf_fusion_init(&ekf_filter);
    (void)crypto_layer_init();

    last_activity_timestamp = k_uptime_get();
    last_ekf_timestamp = last_activity_timestamp;

    set_hw_test_led_state(HW_STATE_IDLE_DISCONNECTED);

    int workq_prio = (APP_MAIN_THREAD_PRIORITY > 0) ?
                     K_PRIO_PREEMPT(APP_MAIN_THREAD_PRIORITY) : K_PRIO_PREEMPT(10);
    k_work_queue_start(&app_work_q, app_work_q_stack,
                       K_THREAD_STACK_SIZEOF(app_work_q_stack),
                       workq_prio, NULL);

    k_work_init_delayable(&heartbeat_work, heartbeat_work_handler);
    k_work_init_delayable(&tcp_service_work, tcp_service_work_handler);

    return 0;
}

void app_run(void)
{
    LOG_INF("Press BUTTON1 to open TCP socket to %s:%d", SERVER_HOST, SERVER_PORT);

    k_work_reschedule(&heartbeat_work, K_NO_WAIT);

    while (1) {
        k_sleep(K_FOREVER);
    }
}
