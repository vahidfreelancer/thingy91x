#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "app.h"

#if defined(CONFIG_APP_EVENT_BUS)
#include "app_events.h"
#endif

LOG_MODULE_REGISTER(main_entry);

int main(void)
{
#if defined(CONFIG_APP_EVENT_BUS)
    int ev_err = app_events_init();
    if (ev_err < 0) {
        LOG_ERR("Event bus initialization failed (err: %d)", ev_err);
        return ev_err;
    }
#endif

    int err = app_init();
    if (err < 0) {
        LOG_ERR("Application profile initialization failed (err: %d)", err);
        return err;
    }

    app_run();

    return 0;
}
