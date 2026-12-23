#ifndef APP_EVENTS_H
#define APP_EVENTS_H

#include <stdint.h>
#include <stdbool.h>
#include <app_event_manager.h>
#include <app_event_manager_profiler_tracer.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Button interaction action types carried by app_button_event.
 */
enum app_button_action {
    APP_BTN_ACTION_SINGLE_CLICK = 0,
    APP_BTN_ACTION_DOUBLE_CLICK,
    APP_BTN_ACTION_LONG_PRESS,
    APP_BTN_ACTION_RELEASED
};

/**
 * @brief Decoupled button interaction event submitted by buttons HAL driver.
 */
struct app_button_event {
    struct app_event_header header;
    uint8_t button_id;
    enum app_button_action action;
};

APP_EVENT_TYPE_DECLARE(app_button_event);

/**
 * @brief Sensor anomaly / threshold alert categories.
 */
enum app_sensor_alert_type {
    APP_ALERT_HIGH_G_IMPACT = 0,
    APP_ALERT_FREEFALL,
    APP_ALERT_MAGNETIC_TAMPER,
    APP_ALERT_LOW_BATTERY
};

/**
 * @brief Decoupled sensor threshold alert event.
 */
struct app_sensor_alert_event {
    struct app_event_header header;
    enum app_sensor_alert_type type;
    float value;
};

APP_EVENT_TYPE_DECLARE(app_sensor_alert_event);

/**
 * @brief Network connectivity state transitions.
 */
enum app_network_state {
    APP_NET_CELLULAR_CONNECTED = 0,
    APP_NET_CELLULAR_DISCONNECTED,
    APP_NET_WIFI_SCAN_COMPLETE,
    APP_NET_TCP_CONNECTED,
    APP_NET_TCP_DISCONNECTED
};

/**
 * @brief Decoupled network connectivity event.
 */
struct app_network_event {
    struct app_event_header header;
    enum app_network_state state;
    int32_t detail;
};

APP_EVENT_TYPE_DECLARE(app_network_event);

/**
 * @brief Initialize the Application Event Manager bus (idempotent).
 *
 * @return 0 on success, negative POSIX error code on failure.
 */
int app_events_init(void);

/**
 * @brief Helper to publish a button event onto the Application Event Manager bus.
 */
int app_events_publish_button(uint8_t button_id, enum app_button_action action);

/**
 * @brief Helper to publish a sensor alert event onto the Application Event Manager bus.
 */
int app_events_publish_sensor_alert(enum app_sensor_alert_type type, float value);

/**
 * @brief Helper to publish a network event onto the Application Event Manager bus.
 */
int app_events_publish_network(enum app_network_state state, int32_t detail);

#ifdef __cplusplus
}
#endif

#endif /* APP_EVENTS_H */
