#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "wifi_scan.h"

#if defined(CONFIG_NET_L2_WIFI_MGMT) || defined(CONFIG_WIFI)
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/wifi_mgmt.h>
#endif

#if defined(CONFIG_APP_EVENT_BUS)
#include "app_events.h"
#endif

LOG_MODULE_REGISTER(wifi_scan_driver);

#define WIFI_MAX_STORED_APS   8
#define WIFI_SCAN_TIMEOUT_MS  15000

#if defined(CONFIG_NET_L2_WIFI_MGMT) || defined(CONFIG_WIFI)
static struct net_mgmt_event_callback wifi_mgmt_cb;
static K_SEM_DEFINE(wifi_scan_sem, 0, 1);
static bool cb_registered = false;
#endif

static const struct device *wifi_dev = NULL;
static enum app_wifi_state current_state = APP_WIFI_STATE_DISCONNECTED;
static char connected_ap[33] = "";
static char assigned_ip[16] = "0.0.0.0";
static int16_t current_rssi = 0;
static uint8_t current_channel = 0;

static struct wifi_ap_info scan_results_storage[WIFI_MAX_STORED_APS];
static uint16_t scan_ap_count = 0;
static bool scan_completed = false;

#if defined(CONFIG_NET_L2_WIFI_MGMT) || defined(CONFIG_WIFI)
static struct net_if *get_wifi_iface(void)
{
    struct net_if *iface = NULL;

    if (wifi_dev && device_is_ready(wifi_dev)) {
        iface = net_if_lookup_by_dev(wifi_dev);
        if (!iface) {
            LOG_WRN("Failed to look up net_if for Wi-Fi device %s", wifi_dev->name);
        }
    }

    if (!iface) {
        iface = net_if_get_first_wifi();
    }

    if (!iface) {
        iface = net_if_get_default();
        if (iface) {
            LOG_WRN("Falling back to default net_if: %p", (void *)iface);
        }
    }

    return iface;
}

static void handle_wifi_scan_result(struct net_mgmt_event_callback *cb)
{
    const struct wifi_scan_result *entry = (const struct wifi_scan_result *)cb->info;
    if (!entry) {
        return;
    }

    if (scan_ap_count < WIFI_MAX_STORED_APS) {
        struct wifi_ap_info *ap = &scan_results_storage[scan_ap_count];
        memset(ap, 0, sizeof(*ap));

        size_t ssid_len = entry->ssid_length;
        if (ssid_len > 32U) {
            ssid_len = 32U;
        }
        if (ssid_len > 0U) {
            memcpy(ap->ssid, entry->ssid, ssid_len);
        }
        ap->ssid[ssid_len] = '\0';

        memcpy(ap->bssid, entry->mac, sizeof(ap->bssid));
        ap->rssi_dbm = entry->rssi;
        ap->channel = entry->channel;
        ap->band = (entry->band == WIFI_FREQ_BAND_5_GHZ) ? 1U : 0U;

        scan_ap_count++;
    }
}

static void wifi_mgmt_event_handler(struct net_mgmt_event_callback *cb,
                                    uint64_t mgmt_event,
                                    struct net_if *iface)
{
    ARG_UNUSED(iface);

    switch (mgmt_event) {
    case NET_EVENT_WIFI_SCAN_RESULT:
        handle_wifi_scan_result(cb);
        break;
    case NET_EVENT_WIFI_SCAN_DONE:
        scan_completed = true;
        LOG_INF("Wi-Fi scan completed. Discovered %u APs.", scan_ap_count);
        k_sem_give(&wifi_scan_sem);
#if defined(CONFIG_APP_EVENT_BUS)
        app_events_publish_network(APP_NET_WIFI_SCAN_COMPLETE, (int32_t)scan_ap_count);
#endif
        break;
    default:
        break;
    }
}
#endif

int wifi_scan_init(void)
{
#if defined(CONFIG_WIFI_NRF70)
#if DT_HAS_CHOSEN(zephyr_wifi)
    wifi_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_wifi));
#elif DT_HAS_COMPAT_STATUS_OKAY(nordic_wlan)
    wifi_dev = DEVICE_DT_GET_ANY(nordic_wlan);
#elif DT_HAS_COMPAT_STATUS_OKAY(nordic_nrf70)
    wifi_dev = DEVICE_DT_GET_ANY(nordic_nrf70);
#elif DT_HAS_COMPAT_STATUS_OKAY(nordic_nrf7002)
    wifi_dev = DEVICE_DT_GET_ANY(nordic_nrf7002);
#endif
#endif /* CONFIG_WIFI_NRF70 */

#if defined(CONFIG_NET_L2_WIFI_MGMT) || defined(CONFIG_WIFI)
    if (!wifi_dev) {
        struct net_if *iface = net_if_get_first_wifi();
        wifi_dev = iface ? net_if_get_device(iface) : NULL;
    }
#endif

    if (wifi_dev == NULL) {
        LOG_ERR("nRF7002 Wi-Fi device not found in devicetree!");
    } else if (!device_is_ready(wifi_dev)) {
        LOG_ERR("nRF7002 Wi-Fi device '%s' is not ready!", wifi_dev->name);
    } else {
        LOG_INF("nRF7002 Wi-Fi 6 Companion IC '%s' initialized successfully.", wifi_dev->name);
    }

#if defined(CONFIG_NET_L2_WIFI_MGMT) || defined(CONFIG_WIFI)
    if (!cb_registered) {
        net_mgmt_init_event_callback(&wifi_mgmt_cb,
                                     wifi_mgmt_event_handler,
                                     NET_EVENT_WIFI_SCAN_RESULT | NET_EVENT_WIFI_SCAN_DONE);
        net_mgmt_add_event_callback(&wifi_mgmt_cb);
        cb_registered = true;
    }
#endif

    current_state = APP_WIFI_STATE_DISCONNECTED;
    connected_ap[0] = '\0';
    strncpy(assigned_ip, "0.0.0.0", sizeof(assigned_ip));
    current_rssi = 0;
    current_channel = 0;
    scan_ap_count = 0;
    scan_completed = false;
    memset(scan_results_storage, 0, sizeof(scan_results_storage));

    return 0;
}

int wifi_scan_trigger(void)
{
    current_state = APP_WIFI_STATE_SCANNING;
    scan_ap_count = 0;
    scan_completed = false;
    memset(scan_results_storage, 0, sizeof(scan_results_storage));

    LOG_INF("Initiating 2.4 GHz & 5 GHz Wi-Fi scan for location BSSIDs...");

#if defined(CONFIG_NET_L2_WIFI_MGMT) || defined(CONFIG_WIFI)
    k_sem_reset(&wifi_scan_sem);
    struct net_if *iface = get_wifi_iface();
    if (iface) {
        if (!net_if_is_up(iface)) {
            (void)net_if_up(iface);
        }

        int ret = net_mgmt(NET_REQUEST_WIFI_SCAN, iface, NULL, 0);
        if (ret < 0) {
            LOG_WRN("Wi-Fi scan request returned error %d", ret);
            scan_completed = true;
            k_sem_give(&wifi_scan_sem);
            current_state = APP_WIFI_STATE_DISCONNECTED;
            return ret;
        }
        return 0;
    }
#endif

    scan_completed = true;
#if defined(CONFIG_NET_L2_WIFI_MGMT) || defined(CONFIG_WIFI)
    k_sem_give(&wifi_scan_sem);
#endif
    return -ENODEV;
}

int wifi_scan_get_results(struct wifi_scan_data *data)
{
    if (!data) {
        return -EINVAL;
    }

#if defined(CONFIG_NET_L2_WIFI_MGMT) || defined(CONFIG_WIFI)
    if (!scan_completed) {
        if (k_sem_take(&wifi_scan_sem, K_MSEC(WIFI_SCAN_TIMEOUT_MS)) != 0) {
            LOG_WRN("Wi-Fi scan timed out after %d ms", WIFI_SCAN_TIMEOUT_MS);
        }
    }
#endif

    data->ap_count = scan_ap_count;
    data->valid = scan_completed;

    for (uint16_t i = 0; i < scan_ap_count && i < WIFI_MAX_STORED_APS; i++) {
        data->results[i] = scan_results_storage[i];
    }

    if (data->ap_count > 0) {
        LOG_INF("Discovered %u Wi-Fi Access Points:", data->ap_count);
        for (uint16_t i = 0; i < data->ap_count && i < WIFI_MAX_STORED_APS; i++) {
            LOG_INF("  AP %u: '%s' (%02X:%02X:%02X:%02X:%02X:%02X, %d dBm, Ch %u, %s)",
                    i + 1U,
                    data->results[i].ssid[0] ? data->results[i].ssid : "<Hidden>",
                    data->results[i].bssid[0], data->results[i].bssid[1], data->results[i].bssid[2],
                    data->results[i].bssid[3], data->results[i].bssid[4], data->results[i].bssid[5],
                    data->results[i].rssi_dbm, data->results[i].channel,
                    (data->results[i].band == 1U) ? "5GHz" : "2.4GHz");
        }
    } else {
        LOG_INF("No Wi-Fi Access Points discovered in range.");
    }

    current_state = (connected_ap[0] != '\0') ? APP_WIFI_STATE_CONNECTED : APP_WIFI_STATE_DISCONNECTED;
    return 0;
}

int wifi_connect(const char *ssid, const char *password)
{
    if (!ssid || ssid[0] == '\0') {
        return -EINVAL;
    }

    current_state = APP_WIFI_STATE_CONNECTING;
    LOG_INF("Requesting Wi-Fi STA association to '%s'...", ssid);

#if defined(CONFIG_NET_L2_WIFI_MGMT) && defined(CONFIG_WIFI_NM_WPA_SUPPLICANT)
    struct net_if *iface = get_wifi_iface();
    if (iface) {
        struct wifi_connect_req_params params = {0};
        params.ssid = (const uint8_t *)ssid;
        params.ssid_length = strlen(ssid);
        if (password && password[0] != '\0') {
            params.psk = (const uint8_t *)password;
            params.psk_length = strlen(password);
            params.security = WIFI_SECURITY_TYPE_PSK;
        } else {
            params.security = WIFI_SECURITY_TYPE_NONE;
        }
        params.channel = WIFI_CHANNEL_ANY;
        params.band = WIFI_FREQ_BAND_UNKNOWN;

        int ret = net_mgmt(NET_REQUEST_WIFI_CONNECT, iface, &params, sizeof(params));
        if (ret < 0) {
            LOG_WRN("Wi-Fi STA connect failed (err: %d)", ret);
            current_state = APP_WIFI_STATE_DISCONNECTED;
            return ret;
        }
    }
#else
    ARG_UNUSED(password);
#endif

    strncpy(connected_ap, ssid, sizeof(connected_ap) - 1U);
    connected_ap[sizeof(connected_ap) - 1U] = '\0';
    current_state = APP_WIFI_STATE_CONNECTED;
    return 0;
}

int wifi_disconnect(void)
{
#if defined(CONFIG_NET_L2_WIFI_MGMT) && defined(CONFIG_WIFI_NM_WPA_SUPPLICANT)
    struct net_if *iface = get_wifi_iface();
    if (iface) {
        (void)net_mgmt(NET_REQUEST_WIFI_DISCONNECT, iface, NULL, 0);
    }
#endif

    current_state = APP_WIFI_STATE_DISCONNECTED;
    connected_ap[0] = '\0';
    strncpy(assigned_ip, "0.0.0.0", sizeof(assigned_ip));
    current_rssi = 0;
    current_channel = 0;
    return 0;
}

int wifi_get_status(struct app_wifi_status *status)
{
    if (!status) {
        return -EINVAL;
    }

    status->state = current_state;
    strncpy(status->connected_ssid, connected_ap, sizeof(status->connected_ssid) - 1U);
    status->connected_ssid[sizeof(status->connected_ssid) - 1U] = '\0';
    strncpy(status->ip_addr, assigned_ip, sizeof(status->ip_addr) - 1U);
    status->ip_addr[sizeof(status->ip_addr) - 1U] = '\0';
    status->rssi_dbm = current_rssi;
    status->channel = current_channel;

    return 0;
}

int wifi_scan_sleep(void)
{
#if defined(CONFIG_NET_L2_WIFI_MGMT) || defined(CONFIG_WIFI)
    struct net_if *iface = get_wifi_iface();
    if (iface && net_if_is_up(iface)) {
        int err = net_if_down(iface);
        if (err < 0 && err != -EALREADY) {
            LOG_WRN("Failed to bring Wi-Fi interface down for low-power sleep (err: %d)", err);
            return err;
        }
        LOG_INF("nRF7002 Wi-Fi interface powered down into low-power state.");
    }
#endif
    current_state = APP_WIFI_STATE_DISCONNECTED;
    return 0;
}
