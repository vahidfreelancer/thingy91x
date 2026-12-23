#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "app.h"

LOG_MODULE_REGISTER(app_hello_world);

static struct k_work_delayable hello_work;

static void hello_work_handler(struct k_work *work)
{
    ARG_UNUSED(work);
    LOG_INF("Hello World from Nordic Thingy:91 X!");
    k_work_reschedule(&hello_work, K_SECONDS(1));
}

int app_init(void)
{
    LOG_INF("Hello World profile initialized.");
    k_work_init_delayable(&hello_work, hello_work_handler);
    return 0;
}

void app_run(void)
{
    k_work_reschedule(&hello_work, K_NO_WAIT);

    while (1) {
        k_sleep(K_FOREVER);
    }
}
