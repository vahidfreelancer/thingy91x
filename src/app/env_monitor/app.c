#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "app_config.h"
#include "app_events.h"
#include "cellular.h"
#include "crypto_layer.h"
#include "environment.h"
#include "high_g.h"
#include "led.h"
#include "pmic.h"
#include "storage.h"

LOG_MODULE_REGISTER(app_env_monitor);

#define RAD_TO_DEG_F 57.2957795f

#define ENV_WORKQ_STACK_SIZE \
    ((APP_MAIN_THREAD_STACK_SIZE >= 4096) ? APP_MAIN_THREAD_STACK_SIZE : 4096)

struct attitude_sample {
    uint32_t uptime_sec;
    float angle_x_deg;
    float angle_y_deg;
    float angle_z_deg;
    bool valid;
};

static struct k_work_q env_work_q;
static K_THREAD_STACK_DEFINE(env_work_q_stack, ENV_WORKQ_STACK_SIZE);
static struct k_work_delayable attitude_sample_work;
static struct k_work_delayable env_report_work;

static K_SEM_DEFINE(lte_ready_sem, 0, 1);

/* Static ring-like sample buffer (no heap allocation after boot) */
static struct attitude_sample attitude_buf[ENV_ATTITUDE_MAX_SAMPLES];
static uint32_t attitude_count = 0;

static struct env_sensor_data env_data;
static struct high_g_data accel_data;
static struct pmic_battery_data batt_data;
static struct cellular_signal_info cell_info;
static struct cellular_network_metadata cell_meta;
static char json_payload[ENV_JSON_BUFFER_SIZE];
/* Wire frame: [4-byte BE length] [12-byte ChaCha20 nonce] [ciphertext] */
static uint8_t wire_packet[4U + CRYPTO_CHACHA20_PACKET_OVERHEAD + ENV_JSON_BUFFER_SIZE];
static struct crypto_chacha20_ctx crypto_ctx;
static uint32_t report_seq = 0;

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

static int parse_hex_key(const char *hex, uint8_t out[CRYPTO_CHACHA20_KEY_SIZE])
{
    if (!hex || strlen(hex) != (CRYPTO_CHACHA20_KEY_SIZE * 2U)) {
        return -EINVAL;
    }

    for (size_t i = 0U; i < CRYPTO_CHACHA20_KEY_SIZE; i++) {
        int hi = hex_nibble(hex[i * 2U]);
        int lo = hex_nibble(hex[(i * 2U) + 1U]);
        if (hi < 0 || lo < 0) {
            return -EINVAL;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }

    return 0;
}

static const char *charge_status_to_str(enum pmic_charge_status status)
{
    switch (status) {
    case PMIC_DISCHARGING: return "discharging";
    case PMIC_CHARGING:    return "charging";
    case PMIC_CHARGED:     return "charged";
    case PMIC_POWERED_USB: return "usb_powered";
    default:               return "unknown";
    }
}

static float calculate_altitude_m(float pressure_hpa)
{
    if (pressure_hpa <= 0.0f) {
        return 0.0f;
    }

    /* International Barometric Formula: h = 44330.77 * (1 - (P / 1013.25)^0.190295) */
    return 44330.77f * (1.0f - powf(pressure_hpa / 1013.25f, 0.190295f));
}

static bool env_monitor_event_handler(const struct app_event_header *aeh)
{
    if (is_app_network_event(aeh)) {
        const struct app_network_event *ev = cast_app_network_event(aeh);
        if (ev->state == APP_NET_CELLULAR_CONNECTED) {
            k_sem_give(&lte_ready_sem);
        }
    }
    return false;
}

APP_EVENT_LISTENER(app_env_monitor, env_monitor_event_handler);
APP_EVENT_SUBSCRIBE(app_env_monitor, app_network_event);

static void sample_attitude_only(void)
{
    memset(&accel_data, 0, sizeof(accel_data));
    int err = high_g_read(&accel_data);
    (void)high_g_sleep();

    struct attitude_sample s = {
        .uptime_sec = (uint32_t)(k_uptime_get() / 1000LL),
        .angle_x_deg = 0.0f,
        .angle_y_deg = 0.0f,
        .angle_z_deg = 0.0f,
        .valid = false,
    };

    if (err == 0 && accel_data.valid) {
        float ax = accel_data.accel_x;
        float ay = accel_data.accel_y;
        float az = accel_data.accel_z;

        /* Tilt angles derived from 3-axis ultra-low-power accelerometer */
        s.angle_x_deg = atan2f(ay, az) * RAD_TO_DEG_F;
        s.angle_y_deg = atan2f(-ax, sqrtf((ay * ay) + (az * az))) * RAD_TO_DEG_F;
        s.angle_z_deg = atan2f(sqrtf((ax * ax) + (ay * ay)), az) * RAD_TO_DEG_F;
        s.valid = true;

        LOG_INF("[ATTITUDE #%u] t=%us | x=%.2f deg | y=%.2f deg | z=%.2f deg",
                attitude_count + 1U, s.uptime_sec,
                (double)s.angle_x_deg, (double)s.angle_y_deg, (double)s.angle_z_deg);
    } else {
        LOG_ERR("Failed to read attitude accelerometer (err: %d)", err);
    }

    if (attitude_count < ENV_ATTITUDE_MAX_SAMPLES) {
        attitude_buf[attitude_count++] = s;
    } else {
        /* Keep the most recent ENV_ATTITUDE_MAX_SAMPLES entries */
        memmove(&attitude_buf[0], &attitude_buf[1],
                (ENV_ATTITUDE_MAX_SAMPLES - 1U) * sizeof(attitude_buf[0]));
        attitude_buf[ENV_ATTITUDE_MAX_SAMPLES - 1U] = s;
    }
}

static void attitude_sample_handler(struct k_work *work)
{
    ARG_UNUSED(work);

    /* Wake only the ultra-low-power accelerometer, buffer attitude, and sleep */
    sample_attitude_only();

    k_work_reschedule_for_queue(&env_work_q, &attitude_sample_work,
                                K_SECONDS(ENV_ATTITUDE_INTERVAL_SEC));
}

static int wait_for_cellular_attach(void)
{
    int64_t deadline = k_uptime_get() + ((int64_t)ENV_LTE_ATTACH_TIMEOUT_SEC * 1000LL);

    while (k_uptime_get() < deadline) {
        (void)cellular_modem_get_signal_info(&cell_info);
        if (cell_info.registered) {
            return 0;
        }

        int64_t remaining_ms = deadline - k_uptime_get();
        if (remaining_ms <= 0) {
            break;
        }

        int64_t wait_ms = (remaining_ms < 2000) ? remaining_ms : 2000;
        if (k_sem_take(&lte_ready_sem, K_MSEC(wait_ms)) == 0) {
            (void)cellular_modem_get_signal_info(&cell_info);
            if (cell_info.registered) {
                return 0;
            }
        }
    }

    return -ETIMEDOUT;
}

static int send_json_over_tcp(const char *payload, size_t len)
{
    if (!payload || len == 0U) {
        return -EINVAL;
    }

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(ENV_SERVER_PORT);

    struct zsock_addrinfo hints = {
        .ai_family = AF_INET,
        .ai_socktype = SOCK_STREAM,
    };
    struct zsock_addrinfo *res = NULL;
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%d", ENV_SERVER_PORT);

    int err = zsock_getaddrinfo(ENV_SERVER_HOST, port_str, &hints, &res);
    if (err == 0 && res) {
        struct sockaddr_in *in = (struct sockaddr_in *)res->ai_addr;
        server_addr.sin_addr = in->sin_addr;
        zsock_freeaddrinfo(res);
    } else {
        LOG_WRN("[ENV NET] DNS lookup for '%s' failed (%d); using fallback %s",
                ENV_SERVER_HOST, err, ENV_SERVER_FALLBACK_IP);
        if (zsock_inet_pton(AF_INET, ENV_SERVER_FALLBACK_IP, &server_addr.sin_addr) != 1) {
            return -EINVAL;
        }
    }

    int fd = zsock_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        int sock_err = (errno > 0) ? -errno : -EIO;
        LOG_ERR("[ENV NET] zsock_socket failed (err: %d)", sock_err);
        return sock_err;
    }

    struct timeval timeout = {
        .tv_sec = 5,
        .tv_usec = 0,
    };
    (void)zsock_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    (void)zsock_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    err = zsock_connect(fd, (struct sockaddr *)&server_addr, sizeof(server_addr));
    if (err < 0) {
        int conn_err = (errno > 0) ? -errno : -ECONNREFUSED;
        LOG_ERR("[ENV NET] Connect to %s:%d failed (err: %d)",
                ENV_SERVER_HOST, ENV_SERVER_PORT, conn_err);
        (void)zsock_close(fd);
        return conn_err;
    }

    size_t total_sent = 0U;
    while (total_sent < len) {
        ssize_t sent = zsock_send(fd, payload + total_sent, len - total_sent, 0);
        if (sent <= 0) {
            int send_err = (errno > 0) ? -errno : -EIO;
            LOG_ERR("[ENV NET] zsock_send failed (err: %d)", send_err);
            (void)zsock_close(fd);
            return send_err;
        }
        total_sent += (size_t)sent;
    }

    (void)zsock_close(fd);
    LOG_INF("[ENV NET] Sent %u bytes to %s:%d",
            (unsigned int)total_sent, ENV_SERVER_HOST, ENV_SERVER_PORT);
    return 0;
}

static int build_json_report(char *buf, size_t max_len, float altitude_m)
{
    size_t offset = 0U;

    int written = snprintf(
        buf, max_len,
        "{\"profile\":\"env_monitor\",\"board\":\"Thingy:91 X PCA20065\","
        "\"seq\":%u,\"uptime_sec\":%u,\"report_interval_sec\":%u,"
        "\"attitude_interval_sec\":%u,\"attitude_count\":%u,\"attitude\":[",
        report_seq,
        (unsigned int)(k_uptime_get() / 1000LL),
        (unsigned int)ENV_REPORT_INTERVAL_SEC,
        (unsigned int)ENV_ATTITUDE_INTERVAL_SEC,
        (unsigned int)attitude_count);
    if (written < 0 || (size_t)written >= max_len) {
        return -ENOSPC;
    }
    offset = (size_t)written;

    for (uint32_t i = 0U; i < attitude_count; i++) {
        size_t rem = max_len - offset;
        written = snprintf(
            buf + offset, rem,
            "%s{\"t\":%u,\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"valid\":%s}",
            (i > 0U) ? "," : "",
            attitude_buf[i].uptime_sec,
            (double)attitude_buf[i].angle_x_deg,
            (double)attitude_buf[i].angle_y_deg,
            (double)attitude_buf[i].angle_z_deg,
            attitude_buf[i].valid ? "true" : "false");
        if (written < 0 || (size_t)written >= rem) {
            return -ENOSPC;
        }
        offset += (size_t)written;
    }

    size_t rem = max_len - offset;
    written = snprintf(
        buf + offset, rem,
        "],"
        "\"env\":{\"valid\":%s,\"temperature_c\":%.2f,\"humidity_pct\":%.2f,"
        "\"pressure_hpa\":%.2f,\"altitude_m\":%.2f,\"gas_resistance_ohm\":%.0f,"
        "\"iaq_index\":%u},"
        "\"battery\":{\"valid\":%s,\"voltage_mv\":%u,\"current_ma\":%d,"
        "\"power_mw\":%.2f,\"soc_pct\":%.1f,\"remaining_mah\":%u,"
        "\"charge_status\":\"%s\",\"low_battery_alert\":%s},"
        "\"cellular\":{\"registered\":%s,\"rsrp_dbm\":%d,\"rsrq_db\":%d,"
        "\"snr_db\":%d,\"cell_id\":\"0x%08X\",\"mcc\":%u,\"mnc\":%u,"
        "\"operator\":\"%s\",\"rat\":\"%s\",\"band\":%u,\"tac\":%u,"
        "\"ip\":\"%s\",\"roaming\":%s}}\n",
        env_data.valid ? "true" : "false",
        (double)env_data.temperature,
        (double)env_data.humidity,
        (double)env_data.pressure,
        (double)altitude_m,
        (double)env_data.gas_resistance,
        (unsigned int)env_data.iaq_index,
        batt_data.valid ? "true" : "false",
        (unsigned int)batt_data.voltage_mv,
        (int)batt_data.current_ma,
        (double)batt_data.power_mw,
        (double)batt_data.soc_percent,
        (unsigned int)batt_data.remaining_capacity_mah,
        charge_status_to_str(batt_data.charge_status),
        batt_data.low_battery_alert ? "true" : "false",
        cell_info.registered ? "true" : "false",
        (int)cell_info.rsrp_dbm,
        (int)cell_info.rsrq_db,
        (int)cell_info.snr_db,
        cell_info.cell_id,
        (unsigned int)cell_info.mcc,
        (unsigned int)cell_info.mnc,
        cell_meta.operator_name,
        cell_meta.rat_name,
        (unsigned int)cell_meta.band_number,
        (unsigned int)cell_meta.tac,
        cell_meta.ip_address,
        cell_meta.roaming ? "true" : "false");

    if (written < 0 || (size_t)written >= rem) {
        LOG_ERR("JSON payload truncated or formatting failed (offset=%u, written=%d, cap=%u)",
                (unsigned int)offset, written, (unsigned int)max_len);
        return -ENOSPC;
    }

    return (int)(offset + (size_t)written);
}

static void enter_deep_sleep(void)
{
    (void)high_g_sleep();
    (void)env_sensor_sleep();
    (void)pmic_sleep();
    (void)cellular_modem_sleep();
    (void)led_off();

    LOG_INF("[ENV SLEEP] All sensors, modem, and LED off. MCU entering deep sleep.");
}

static void env_report_handler(struct k_work *work)
{
    ARG_UNUSED(work);

    report_seq++;
    LOG_INF("[ENV REPORT #%u] Starting 6-hour measurement & JSON report cycle (%u buffered attitude samples)...",
            report_seq, attitude_count);

    /* 1. Sample environmental sensor and suspend immediately */
    memset(&env_data, 0, sizeof(env_data));
    int err = env_sensor_read(&env_data);
    if (err < 0) {
        LOG_ERR("Failed to read environmental sensor (err: %d)", err);
    }
    (void)env_sensor_sleep();
    float altitude_m = env_data.valid ? calculate_altitude_m(env_data.pressure) : 0.0f;

    /* 2. Sample PMIC / battery fuel gauge and suspend immediately */
    memset(&batt_data, 0, sizeof(batt_data));
    err = pmic_read(&batt_data);
    if (err < 0) {
        LOG_ERR("Failed to read PMIC battery telemetry (err: %d)", err);
    }
    (void)pmic_sleep();

    /* 3. Attach cellular modem with PSM configured for the reporting interval */
    memset(&cell_info, 0, sizeof(cell_info));
    memset(&cell_meta, 0, sizeof(cell_meta));
    k_sem_reset(&lte_ready_sem);

    err = cellular_modem_connect(CELLULAR_MODE_LTE_M);
    if (err < 0) {
        LOG_ERR("Cellular modem connect failed (err: %d)", err);
    } else {
        (void)cellular_modem_set_psm_edrx(true, ENV_REPORT_INTERVAL_SEC, false);
        err = wait_for_cellular_attach();
        if (err < 0) {
            LOG_WRN("Cellular attach timed out after %d s", ENV_LTE_ATTACH_TIMEOUT_SEC);
        }
    }

    (void)cellular_modem_get_signal_info(&cell_info);
    (void)cellular_modem_get_network_metadata(&cell_meta);

    /* 4. Serialize buffered attitude angles, sensor data, and metadata to JSON, then encrypt */
    int payload_len = build_json_report(json_payload, sizeof(json_payload), altitude_m);
    if (payload_len > 0) {
        size_t sealed_len = 0U;
        err = crypto_chacha20_packet_seal(&crypto_ctx,
                                          (const uint8_t *)json_payload,
                                          (size_t)payload_len,
                                          wire_packet + 4U,
                                          sizeof(wire_packet) - 4U,
                                          &sealed_len);
        if (err < 0) {
            LOG_ERR("ChaCha20-256 encryption failed (err: %d)", err);
        } else {
            /* 4-byte big-endian length prefix for TCP stream framing */
            wire_packet[0] = (uint8_t)((sealed_len >> 24) & 0xFFU);
            wire_packet[1] = (uint8_t)((sealed_len >> 16) & 0xFFU);
            wire_packet[2] = (uint8_t)((sealed_len >> 8) & 0xFFU);
            wire_packet[3] = (uint8_t)(sealed_len & 0xFFU);

            LOG_INF("[ENV REPORT #%u] Plain=%d B | Encrypted frame=%u B (ChaCha20-256)",
                    report_seq, payload_len, (unsigned int)(4U + sealed_len));

            if (cell_info.registered) {
                err = send_json_over_tcp((const char *)wire_packet, 4U + sealed_len);
                if (err < 0) {
                    LOG_ERR("Failed to send encrypted 6-hour report (err: %d)", err);
                }
            } else {
                LOG_WRN("Skipping TCP send: cellular modem not registered.");
            }
        }
        crypto_zeroize(json_payload, (size_t)payload_len);
    }

    /* 5. Clear buffered attitude samples after report window */
    attitude_count = 0U;

    /* 6. Power down all subsystems and schedule next 6-hour report */
    enter_deep_sleep();
    k_work_reschedule_for_queue(&env_work_q, &env_report_work,
                                K_SECONDS(ENV_REPORT_INTERVAL_SEC));
}

int app_init(void)
{
    LOG_INF("Initializing Environmental Monitor Profile (15m Attitude Buffer + 6h JSON Report)...");
    LOG_INF("Server: %s:%d | Attitude: %d s | Report: %d s | Max Buffer: %d",
            ENV_SERVER_HOST, ENV_SERVER_PORT,
            ENV_ATTITUDE_INTERVAL_SEC, ENV_REPORT_INTERVAL_SEC,
            ENV_ATTITUDE_MAX_SAMPLES);

    (void)env_sensor_init();
    (void)high_g_init();
    (void)pmic_init();
    (void)led_driver_init();
    (void)storage_init();
    (void)cellular_modem_init();

    int c_err = crypto_layer_init();
    if (c_err < 0) {
        LOG_ERR("Crypto layer init failed (err: %d)", c_err);
        return c_err;
    }

    c_err = crypto_chacha20_init_ctx(&crypto_ctx);
    if (c_err < 0) {
        LOG_ERR("ChaCha20 context init failed (err: %d)", c_err);
        return c_err;
    }

    uint8_t key_buf[CRYPTO_CHACHA20_KEY_SIZE];
    c_err = parse_hex_key(ENV_CRYPTO_KEY_HEX, key_buf);
    if (c_err < 0) {
        LOG_ERR("Invalid CONFIG_APP_ENV_MONITOR_CRYPTO_KEY_HEX (expected 64 hex chars)");
        crypto_zeroize(key_buf, sizeof(key_buf));
        return c_err;
    }

    c_err = crypto_chacha20_set_key(&crypto_ctx, key_buf);
    crypto_zeroize(key_buf, sizeof(key_buf));
    if (c_err < 0) {
        LOG_ERR("Failed to load ChaCha20-256 key into TF-M (err: %d)", c_err);
        return c_err;
    }

    /* Immediately suspend every peripheral, radio, and LED */
    enter_deep_sleep();

    int workq_prio = (APP_MAIN_THREAD_PRIORITY > 0) ?
                     K_PRIO_PREEMPT(APP_MAIN_THREAD_PRIORITY) : K_PRIO_PREEMPT(5);
    k_work_queue_start(&env_work_q, env_work_q_stack,
                       K_THREAD_STACK_SIZEOF(env_work_q_stack),
                       workq_prio, NULL);

    k_work_init_delayable(&attitude_sample_work, attitude_sample_handler);
    k_work_init_delayable(&env_report_work, env_report_handler);

    return 0;
}

void app_run(void)
{
    LOG_INF("Running Environmental Monitor Node (attitude every %d s, JSON report every %d s)...",
            ENV_ATTITUDE_INTERVAL_SEC, ENV_REPORT_INTERVAL_SEC);

    k_work_reschedule_for_queue(&env_work_q, &attitude_sample_work, K_NO_WAIT);
    k_work_reschedule_for_queue(&env_work_q, &env_report_work,
                                K_SECONDS(ENV_REPORT_INTERVAL_SEC));

    while (1) {
        k_sleep(K_FOREVER);
    }
}
