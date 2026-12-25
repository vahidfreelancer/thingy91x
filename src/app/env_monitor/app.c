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
#include "environment.h"
#include "led.h"
#include "pmic.h"
#include "storage.h"

LOG_MODULE_REGISTER(app_env_monitor);

#define ENV_WORKQ_STACK_SIZE \
    ((APP_MAIN_THREAD_STACK_SIZE >= 4096) ? APP_MAIN_THREAD_STACK_SIZE : 4096)

static struct k_work_q env_work_q;
static K_THREAD_STACK_DEFINE(env_work_q_stack, ENV_WORKQ_STACK_SIZE);
static struct k_work_delayable env_report_work;

static K_SEM_DEFINE(lte_ready_sem, 0, 1);

static struct env_sensor_data env_data;
static struct pmic_battery_data batt_data;
static struct cellular_signal_info cell_info;
static struct cellular_network_metadata cell_meta;
static char json_payload[ENV_JSON_BUFFER_SIZE];
static uint32_t report_seq = 0;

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
    int written = snprintf(
        buf, max_len,
        "{\"profile\":\"env_monitor\",\"board\":\"Thingy:91 X PCA20065\","
        "\"seq\":%u,\"uptime_sec\":%u,\"report_interval_sec\":%u,"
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
        report_seq,
        (unsigned int)(k_uptime_get() / 1000LL),
        (unsigned int)ENV_REPORT_INTERVAL_SEC,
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

    if (written < 0 || (size_t)written >= max_len) {
        LOG_ERR("JSON payload truncated or formatting failed (written=%d, cap=%u)",
                written, (unsigned int)max_len);
        return -ENOSPC;
    }

    return written;
}

static void enter_deep_sleep(void)
{
    (void)env_sensor_sleep();
    (void)pmic_sleep();
    (void)cellular_modem_sleep();
    (void)led_off();

    LOG_INF("[ENV SLEEP] Peripherals, modem, and LED powered down. Sleeping for %d s (1 hour).",
            ENV_REPORT_INTERVAL_SEC);
}

static void env_report_handler(struct k_work *work)
{
    ARG_UNUSED(work);

    report_seq++;
    LOG_INF("[ENV WAKE #%u] Starting hourly measurement & JSON report cycle...", report_seq);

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

    /* 4. Serialize all sensor data and metadata to JSON and transmit over TCP */
    int payload_len = build_json_report(json_payload, sizeof(json_payload), altitude_m);
    if (payload_len > 0) {
        LOG_INF("[ENV JSON #%u] %s", report_seq, json_payload);
        if (cell_info.registered) {
            err = send_json_over_tcp(json_payload, (size_t)payload_len);
            if (err < 0) {
                LOG_ERR("Failed to send hourly JSON report (err: %d)", err);
            }
        } else {
            LOG_WRN("Skipping TCP send: cellular modem not registered.");
        }
    }

    /* 5. Power down all subsystems and schedule next wake-up */
    enter_deep_sleep();
    k_work_reschedule_for_queue(&env_work_q, &env_report_work,
                                K_SECONDS(ENV_REPORT_INTERVAL_SEC));
}

int app_init(void)
{
    LOG_INF("Initializing Environmental Monitor Profile (Hourly JSON Report + Deep Sleep)...");
    LOG_INF("Target Server: %s:%d | Interval: %d s | LTE Timeout: %d s",
            ENV_SERVER_HOST, ENV_SERVER_PORT,
            ENV_REPORT_INTERVAL_SEC, ENV_LTE_ATTACH_TIMEOUT_SEC);

    (void)env_sensor_init();
    (void)pmic_init();
    (void)led_driver_init();
    (void)storage_init();
    (void)cellular_modem_init();

    /* Keep RGB LED off to minimize power draw */
    (void)led_off();

    int workq_prio = (APP_MAIN_THREAD_PRIORITY > 0) ?
                     K_PRIO_PREEMPT(APP_MAIN_THREAD_PRIORITY) : K_PRIO_PREEMPT(5);
    k_work_queue_start(&env_work_q, env_work_q_stack,
                       K_THREAD_STACK_SIZEOF(env_work_q_stack),
                       workq_prio, NULL);

    k_work_init_delayable(&env_report_work, env_report_handler);

    return 0;
}

void app_run(void)
{
    LOG_INF("Running Environmental Monitor Node (wake every %d s, report JSON, deep sleep)...",
            ENV_REPORT_INTERVAL_SEC);

    k_work_reschedule_for_queue(&env_work_q, &env_report_work, K_NO_WAIT);

    while (1) {
        k_sleep(K_FOREVER);
    }
}
