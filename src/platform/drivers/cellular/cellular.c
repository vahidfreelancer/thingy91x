#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cellular.h"

#if defined(CONFIG_NRF_MODEM_LIB)
#include <modem/nrf_modem_lib.h>
#include <nrf_modem_at.h>
#endif

#if defined(CONFIG_LTE_LINK_CONTROL)
#include <modem/lte_lc.h>
#endif

#if defined(CONFIG_APP_EVENT_BUS)
#include "app_events.h"
#endif

LOG_MODULE_REGISTER(cellular_driver);

static enum cellular_modem_mode current_mode = CELLULAR_MODE_OFFLINE;
static bool modem_initialized = false;
static bool is_registered = false;
static bool is_roaming = false;

static int16_t cached_rsrp_dbm = -140;
static int16_t cached_rsrq_db = -20;
static int16_t cached_snr_db = 0;
static uint32_t cached_cell_id = 0;
static uint16_t cached_mcc = 0;
static uint16_t cached_mnc = 0;
static uint16_t cached_band = 0;
static uint16_t cached_tac = 0;
static char cached_operator[32] = "";
static char cached_ip[16] = "0.0.0.0";
static char cached_rat[16] = "NONE";

#if defined(CONFIG_LTE_LINK_CONTROL)
static void lte_evt_handler(const struct lte_lc_evt *const evt)
{
    if (!evt) {
        return;
    }

    switch (evt->type) {
    case LTE_LC_EVT_NW_REG_STATUS:
        if (evt->nw_reg_status == LTE_LC_NW_REG_REGISTERED_HOME ||
            evt->nw_reg_status == LTE_LC_NW_REG_REGISTERED_ROAMING) {
            bool was_registered = is_registered;
            is_registered = true;
            is_roaming = (evt->nw_reg_status == LTE_LC_NW_REG_REGISTERED_ROAMING);
            LOG_INF("[CELLULAR] LTE registered (%s)", is_roaming ? "ROAMING" : "HOME");
#if defined(CONFIG_APP_EVENT_BUS)
            if (!was_registered) {
                app_events_publish_network(APP_NET_CELLULAR_CONNECTED, (int32_t)evt->nw_reg_status);
            }
#else
            ARG_UNUSED(was_registered);
#endif
        } else if (evt->nw_reg_status == LTE_LC_NW_REG_SEARCHING) {
            LOG_INF("[CELLULAR] Searching for LTE-M / NB-IoT network...");
        } else if (evt->nw_reg_status == LTE_LC_NW_REG_NOT_REGISTERED ||
                   evt->nw_reg_status == LTE_LC_NW_REG_REGISTRATION_DENIED) {
            if (is_registered || evt->nw_reg_status == LTE_LC_NW_REG_REGISTRATION_DENIED) {
                is_registered = false;
                LOG_WRN("[CELLULAR] LTE registration %s (status=%d)",
                        (evt->nw_reg_status == LTE_LC_NW_REG_REGISTRATION_DENIED) ? "DENIED" : "lost",
                        (int)evt->nw_reg_status);
#if defined(CONFIG_APP_EVENT_BUS)
                app_events_publish_network(APP_NET_CELLULAR_DISCONNECTED, (int32_t)evt->nw_reg_status);
#endif
            }
        }
        break;

    case LTE_LC_EVT_LTE_MODE_UPDATE:
        if (evt->lte_mode == LTE_LC_LTE_MODE_LTEM) {
            strncpy(cached_rat, "LTE-M", sizeof(cached_rat));
            LOG_INF("[CELLULAR RAT] Operator negotiated: LTE-M (Cat-M1)");
        } else if (evt->lte_mode == LTE_LC_LTE_MODE_NBIOT) {
            strncpy(cached_rat, "NB-IoT", sizeof(cached_rat));
            LOG_INF("[CELLULAR RAT] Operator negotiated: NB-IoT (Cat-NB1/NB2)");
        } else {
            strncpy(cached_rat, "NONE", sizeof(cached_rat));
            LOG_INF("[CELLULAR RAT] No active LTE mode (%d)", (int)evt->lte_mode);
        }
        break;

    case LTE_LC_EVT_CELL_UPDATE:
        cached_cell_id = evt->cell.id;
        cached_tac = (uint16_t)(evt->cell.tac & 0xFFFFU);
        break;

    default:
        break;
    }
}
#endif

#if defined(CONFIG_NRF_MODEM_LIB)
static void sanitize_at_response(char *buf)
{
    if (!buf) {
        return;
    }
    /* Replace CR/LF with spaces and strip trailing OK for single-line log output */
    for (char *p = buf; *p != '\0'; p++) {
        if (*p == '\r' || *p == '\n') {
            *p = ' ';
        }
    }
    size_t len = strlen(buf);
    while (len > 0U && buf[len - 1U] == ' ') {
        buf[--len] = '\0';
    }
}

static void log_at_diag_cmd(const char *cmd)
{
    char resp[192] = {0};
    int err = nrf_modem_at_cmd(resp, sizeof(resp), "%s", cmd);
    if (err == 0) {
        sanitize_at_response(resp);
        LOG_INF("[CELL DIAG] %s -> %s", cmd, resp[0] ? resp : "(empty)");
    } else {
        LOG_WRN("[CELL DIAG] %s failed (err=%d)", cmd, err);
    }
}

static void refresh_modem_signal_at(void)
{
    int rsrq_idx = 255;
    int rsrp_idx = 255;

    /* 3GPP TS 27.007 +CESQ: <rxlev>,<ber>,<rscp>,<ecno>,<rsrq>,<rsrp> */
    if (nrf_modem_at_scanf("AT+CESQ",
                           "+CESQ: %*d,%*d,%*d,%*d,%d,%d",
                           &rsrq_idx, &rsrp_idx) == 2) {
        if (rsrp_idx >= 0 && rsrp_idx <= 97) {
            cached_rsrp_dbm = (int16_t)(rsrp_idx - 141);
        }
        if (rsrq_idx >= -30 && rsrq_idx <= 46) {
            cached_rsrq_db = (int16_t)((rsrq_idx / 2) - 20);
        }
    }

    int reg_stat = 0, act = 0, band = 0, rsrp_xm = 255, snr_xm = 127;
    char plmn_str[16] = "";
    /* Nordic %XMONITOR: <reg>,<full>,<short>,<plmn>,<tac>,<AcT>,<band>,<cell_id>,<pci>,<earfcn>,<rsrp>,<snr> */
    if (nrf_modem_at_scanf("AT%XMONITOR",
                           "%%XMONITOR: %d,%*[^,],%*[^,],\"%15[^\"]\",%*[^,],%d,%d,%*[^,],%*d,%*d,%d,%d",
                           &reg_stat, plmn_str, &act, &band, &rsrp_xm, &snr_xm) >= 4) {
        ARG_UNUSED(reg_stat);
        ARG_UNUSED(act);
        if (band > 0) {
            cached_band = (uint16_t)band;
        }
        if (rsrp_xm >= 0 && rsrp_xm <= 97) {
            cached_rsrp_dbm = (int16_t)(rsrp_xm - 141);
        }
        if (snr_xm >= 0 && snr_xm <= 49) {
            cached_snr_db = (int16_t)(snr_xm - 24);
        }
        if (strlen(plmn_str) >= 5U) {
            char mcc_buf[4] = {plmn_str[0], plmn_str[1], plmn_str[2], '\0'};
            cached_mcc = (uint16_t)atoi(mcc_buf);
            cached_mnc = (uint16_t)atoi(&plmn_str[3]);
        }
    }
}

static void refresh_modem_at_telemetry(void)
{
    char resp[192];

    /* Query assigned PDN IPv4 address via +CGPADDR */
    if (nrf_modem_at_cmd(resp, sizeof(resp), "AT+CGPADDR=0") == 0) {
        const char *q1 = strchr(resp, '"');
        if (q1) {
            q1++;
            const char *q2 = strchr(q1, '"');
            const char *comma = strchr(q1, ',');
            const char *end = (comma && (!q2 || comma < q2)) ? comma : q2;
            if (end && (size_t)(end - q1) > 0U && (size_t)(end - q1) < sizeof(cached_ip)) {
                memcpy(cached_ip, q1, (size_t)(end - q1));
                cached_ip[end - q1] = '\0';
            }
        }
    }

    /* Query operator name via +COPS? */
    if (nrf_modem_at_cmd(resp, sizeof(resp), "AT+COPS?") == 0) {
        const char *q1 = strchr(resp, '"');
        if (q1) {
            q1++;
            const char *q2 = strchr(q1, '"');
            if (q2 && (size_t)(q2 - q1) > 0U) {
                size_t len = (size_t)(q2 - q1);
                if (len >= sizeof(cached_operator)) {
                    len = sizeof(cached_operator) - 1U;
                }
                memcpy(cached_operator, q1, len);
                cached_operator[len] = '\0';
            }
        }
    }
}
#endif

int cellular_modem_init(void)
{
    if (modem_initialized) {
        return 0;
    }

#if defined(CONFIG_NRF_MODEM_LIB)
    int err = nrf_modem_lib_init();
    if (err < 0 && err != -EALREADY) {
        LOG_WRN("nRF Modem Library init returned %d; cellular telemetry in fallback mode.", err);
    } else {
        LOG_INF("nRF9151 Modem Library initialized.");
        /* Enable extended CEREG=5 so AT+CEREG? reports EMM reject cause_type & reject_cause */
        (void)nrf_modem_at_printf("AT+CEREG=5");
    }
#endif

#if defined(CONFIG_LTE_LINK_CONTROL)
    lte_lc_register_handler(lte_evt_handler);
#endif

    current_mode = CELLULAR_MODE_OFFLINE;
    is_registered = false;
    modem_initialized = true;
    return 0;
}

int cellular_modem_connect(enum cellular_modem_mode mode)
{
    if (!modem_initialized) {
        cellular_modem_init();
    }

    if (mode == CELLULAR_MODE_OFFLINE) {
        return cellular_modem_sleep();
    }

    current_mode = mode;
    const char *mode_str = "LTE-M (Cat-M1)";
    switch (mode) {
    case CELLULAR_MODE_LTE_M:        mode_str = "LTE-M (Cat-M1)"; break;
    case CELLULAR_MODE_NB_IOT:       mode_str = "NB-IoT (Cat-NB1/NB2)"; break;
    case CELLULAR_MODE_AUTO:         mode_str = "AUTO (LTE-M + NB-IoT)"; break;
    case CELLULAR_MODE_DECT_NR_PLUS: mode_str = "DECT NR+ Mesh"; break;
    default: break;
    }

    LOG_INF("Initiating asynchronous nRF9151 cellular attach (%s)...", mode_str);

#if defined(CONFIG_LTE_LINK_CONTROL)
    enum lte_lc_system_mode sys_mode = LTE_LC_SYSTEM_MODE_LTEM_GPS;
    if (mode == CELLULAR_MODE_NB_IOT) {
        sys_mode = LTE_LC_SYSTEM_MODE_NBIOT_GPS;
    } else if (mode == CELLULAR_MODE_AUTO) {
        sys_mode = LTE_LC_SYSTEM_MODE_LTEM_NBIOT_GPS;
    }
    (void)lte_lc_system_mode_set(sys_mode, LTE_LC_SYSTEM_MODE_PREFER_AUTO);

    int err = lte_lc_connect_async(lte_evt_handler);
    if (err < 0 && err != -EINPROGRESS && err != -EALREADY) {
        LOG_WRN("lte_lc_connect_async returned %d", err);
        return err;
    }
#else
    is_registered = true;
#endif

    return 0;
}

int cellular_modem_get_signal_info(struct cellular_signal_info *info)
{
    if (!info) {
        return -EINVAL;
    }

#if defined(CONFIG_LTE_LINK_CONTROL)
    enum lte_lc_nw_reg_status reg_status = LTE_LC_NW_REG_NOT_REGISTERED;
    if (lte_lc_nw_reg_status_get(&reg_status) == 0) {
        is_registered = (reg_status == LTE_LC_NW_REG_REGISTERED_HOME ||
                         reg_status == LTE_LC_NW_REG_REGISTERED_ROAMING);
        is_roaming = (reg_status == LTE_LC_NW_REG_REGISTERED_ROAMING);
    }
#endif

#if defined(CONFIG_NRF_MODEM_LIB)
    if (is_registered) {
        refresh_modem_signal_at();
    }
#endif

    info->registered = is_registered;
    if (!is_registered) {
        info->rsrp_dbm = -140;
        info->rsrq_db = -20;
        info->snr_db = 0;
        info->cell_id = cached_cell_id;
        info->mcc = 0;
        info->mnc = 0;
        info->valid = false;
        return 0;
    }

    info->rsrp_dbm = cached_rsrp_dbm;
    info->rsrq_db = cached_rsrq_db;
    info->snr_db = cached_snr_db;
    info->cell_id = cached_cell_id;
    info->mcc = cached_mcc;
    info->mnc = cached_mnc;
    info->valid = true;

    return 0;
}

int cellular_modem_get_network_metadata(struct cellular_network_metadata *meta)
{
    if (!meta) {
        return -EINVAL;
    }

    if (!is_registered) {
        strncpy(meta->operator_name, "Searching...", sizeof(meta->operator_name));
        strncpy(meta->rat_name, cached_rat, sizeof(meta->rat_name) - 1U);
        meta->rat_name[sizeof(meta->rat_name) - 1U] = '\0';
        meta->band_number = cached_band;
        meta->tac = cached_tac;
        strncpy(meta->ip_address, "0.0.0.0", sizeof(meta->ip_address));
        meta->roaming = false;
        return 0;
    }

#if defined(CONFIG_NRF_MODEM_LIB)
    refresh_modem_at_telemetry();
#endif

    if (cached_operator[0] != '\0') {
        strncpy(meta->operator_name, cached_operator, sizeof(meta->operator_name) - 1U);
        meta->operator_name[sizeof(meta->operator_name) - 1U] = '\0';
    } else {
        snprintf(meta->operator_name, sizeof(meta->operator_name), "PLMN %u-%02u",
                 cached_mcc, cached_mnc);
    }

#if defined(CONFIG_LTE_LINK_CONTROL)
    enum lte_lc_lte_mode live_mode = LTE_LC_LTE_MODE_NONE;
    if (lte_lc_lte_mode_get(&live_mode) == 0) {
        if (live_mode == LTE_LC_LTE_MODE_LTEM) {
            strncpy(cached_rat, "LTE-M", sizeof(cached_rat));
        } else if (live_mode == LTE_LC_LTE_MODE_NBIOT) {
            strncpy(cached_rat, "NB-IoT", sizeof(cached_rat));
        }
    }
#endif

    if (strcmp(cached_rat, "NONE") != 0) {
        strncpy(meta->rat_name, cached_rat, sizeof(meta->rat_name) - 1U);
        meta->rat_name[sizeof(meta->rat_name) - 1U] = '\0';
    } else {
        strncpy(meta->rat_name,
                (current_mode == CELLULAR_MODE_NB_IOT) ? "NB-IoT" :
                (current_mode == CELLULAR_MODE_AUTO) ? "AUTO" : "LTE-M",
                sizeof(meta->rat_name));
    }
    meta->band_number = cached_band;
    meta->tac = cached_tac;
    strncpy(meta->ip_address, cached_ip, sizeof(meta->ip_address) - 1U);
    meta->ip_address[sizeof(meta->ip_address) - 1U] = '\0';
    meta->roaming = is_roaming;

    return 0;
}

int cellular_modem_scan_neighbor_cells(struct cellular_neighbor_scan *scan)
{
    if (!scan) {
        return -EINVAL;
    }

    memset(scan, 0, sizeof(*scan));

    if (!is_registered) {
        scan->valid = false;
        return 0;
    }

    /* Populate primary serving cell reference if neighbor scan notification hasn't arrived yet */
    scan->station_count = 1;
    scan->stations[0].cell_id = cached_cell_id;
    scan->stations[0].pci = 0;
    scan->stations[0].rsrp_dbm = cached_rsrp_dbm;
    scan->stations[0].rsrq_db = cached_rsrq_db;
    scan->stations[0].earfcn = 0;
    scan->valid = true;

    return 0;
}

int cellular_modem_set_psm_edrx(bool enable_psm, uint32_t psm_sec, bool enable_edrx)
{
    ARG_UNUSED(psm_sec);

#if defined(CONFIG_LTE_LINK_CONTROL) && defined(CONFIG_LTE_LC_PSM_MODULE)
    int err_psm = lte_lc_psm_req(enable_psm);
    if (err_psm < 0) {
        LOG_WRN("lte_lc_psm_req(%d) returned %d", (int)enable_psm, err_psm);
    }
#elif defined(CONFIG_NRF_MODEM_LIB)
    (void)nrf_modem_at_printf("AT+CPSMS=%d", enable_psm ? 1 : 0);
#endif

#if defined(CONFIG_LTE_LINK_CONTROL) && defined(CONFIG_LTE_LC_EDRX_MODULE)
    int err_edrx = lte_lc_edrx_req(enable_edrx);
    if (err_edrx < 0) {
        LOG_WRN("lte_lc_edrx_req(%d) returned %d", (int)enable_edrx, err_edrx);
    }
#elif defined(CONFIG_NRF_MODEM_LIB)
    (void)nrf_modem_at_printf("AT+CEDRXS=%d", enable_edrx ? 1 : 0);
#endif

    LOG_INF("Configured Cellular Power Budget: PSM=%s | eDRX=%s",
            enable_psm ? "ENABLED" : "DISABLED",
            enable_edrx ? "ENABLED" : "DISABLED");
    return 0;
}

int cellular_modem_log_diagnostics(void)
{
#if defined(CONFIG_NRF_MODEM_LIB)
    LOG_INF("--------- Cellular Registration Diagnostics ---------");
    log_at_diag_cmd("AT+CEREG?");
    log_at_diag_cmd("AT+COPS?");
    log_at_diag_cmd("AT+CSQ");
    log_at_diag_cmd("AT+CESQ");
    log_at_diag_cmd("AT%XSIM?");
    log_at_diag_cmd("AT+CPIN?");
    log_at_diag_cmd("AT%XMONITOR");
    log_at_diag_cmd("AT+CGDCONT?");
    log_at_diag_cmd("AT+CGPADDR=0");
    log_at_diag_cmd("AT+CEER");
    LOG_INF("-----------------------------------------------------");
    return 0;
#else
    LOG_WRN("[CELL DIAG] NRF_MODEM_LIB disabled; AT diagnostics unavailable.");
    return -ENOTSUP;
#endif
}

int cellular_modem_sleep(void)
{
#if defined(CONFIG_LTE_LINK_CONTROL)
    int err = lte_lc_offline();
    if (err < 0) {
        LOG_WRN("Failed to place cellular modem offline (err: %d)", err);
        return err;
    }
#endif

    current_mode = CELLULAR_MODE_OFFLINE;
    is_registered = false;
    strncpy(cached_ip, "0.0.0.0", sizeof(cached_ip));
    LOG_INF("nRF9151 cellular modem placed into low-power flight mode (CFUN=4).");
    return 0;
}
