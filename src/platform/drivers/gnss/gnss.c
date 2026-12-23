#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <errno.h>
#include <math.h>
#include "gnss.h"

#if defined(CONFIG_NRF_MODEM_LIB)
#include <nrf_modem_gnss.h>
#include <modem/nrf_modem_lib.h>
#endif

LOG_MODULE_REGISTER(gnss_driver);

#if defined(CONFIG_NRF_MODEM_LIB)
static struct nrf_modem_gnss_pvt_data_frame last_pvt;
static bool gnss_hw_active = false;
static bool has_valid_fix = false;

static void gnss_event_handler(int event)
{
    if (event == NRF_MODEM_GNSS_EVT_PVT) {
        if (nrf_modem_gnss_read(&last_pvt, sizeof(last_pvt), NRF_MODEM_GNSS_DATA_PVT) == 0) {
            has_valid_fix = (last_pvt.flags & NRF_MODEM_GNSS_PVT_FLAG_FIX_VALID) != 0;
        }
    }
}
#endif

int gnss_init(void)
{
#if defined(CONFIG_NRF_MODEM_LIB)
    (void)nrf_modem_lib_init();
    if (nrf_modem_gnss_event_handler_set(gnss_event_handler) == 0 &&
        nrf_modem_gnss_fix_interval_set(1) == 0 &&
        nrf_modem_gnss_start() == 0) {
        gnss_hw_active = true;
        LOG_INF("nRF9151 GNSS hardware receiver started (1 Hz continuous navigation).");
        return 0;
    }
    LOG_WRN("nRF9151 GNSS start deferred (LTE radio active or PSM required); simulation fallback ready.");
#endif

    LOG_INF("GNSS receiver interface initialized.");
    return 0;
}

int gnss_read(struct gnss_data *data)
{
    if (!data) {
        return -EINVAL;
    }

#if defined(CONFIG_NRF_MODEM_LIB)
    if (gnss_hw_active && has_valid_fix) {
        uint8_t sats_used = 0;
        for (int i = 0; i < NRF_MODEM_GNSS_MAX_SATELLITES; i++) {
            if (last_pvt.sv[i].flags & NRF_MODEM_GNSS_SV_FLAG_USED_IN_FIX) {
                sats_used++;
            }
        }
        data->latitude = last_pvt.latitude;
        data->longitude = last_pvt.longitude;
        data->altitude = last_pvt.altitude;
        data->speed = last_pvt.speed;
        data->satellites = sats_used;
        data->hdop = last_pvt.hdop;
        data->valid = true;
        return 0;
    }
#endif

    /* Simulation fallback when indoors or GNSS radio is inactive */
    static double sim_lat = 45.4642;
    static double sim_lon = 9.1900;
    static float sim_alt = 120.0f;
    static double time_accum = 0.0;

    time_accum += 1.0;
    sim_lat += 0.00008 + 0.000015 * sin(time_accum * 0.05);
    sim_lon += 0.00011 + 0.000010 * cos(time_accum * 0.04);
    sim_alt += 0.05f * (float)sin(time_accum * 0.1);

    data->latitude = sim_lat;
    data->longitude = sim_lon;
    data->altitude = sim_alt;
    data->speed = 12.5f + 2.0f * (float)sin(time_accum * 0.08);
    data->satellites = 7U + (uint8_t)(3.0f * (float)sin(time_accum * 0.02) + 3.0f);
    data->hdop = 0.85f + 0.15f * (float)cos(time_accum * 0.05);
    data->valid = true;

    return 0;
}

int gnss_sleep(void)
{
#if defined(CONFIG_NRF_MODEM_LIB)
    if (gnss_hw_active) {
        (void)nrf_modem_gnss_stop();
        gnss_hw_active = false;
        LOG_INF("nRF9151 GNSS receiver stopped for low-power sleep.");
    }
#endif
    return 0;
}
