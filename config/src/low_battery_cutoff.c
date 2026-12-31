/*
 * Copyright (c) 2026 M0110 ZMK Driver
 * SPDX-License-Identifier: MIT
 *
 * Turn the M0110 off when the battery is nearly empty and back on when USB
 * power arrives.  It draws far more than the nice!nano, and a sagging 5V rail
 * makes it drop and repeat keys.  The nice!nano stays on, so the link and the
 * battery level stay up.
 */

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zmk/event_manager.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/usb.h>
#include <zmk/workqueue.h>

#include "input_m0110.h"
#include "low_battery.h"
#if IS_ENABLED(CONFIG_ZMK_PROFILE_REPORT)
#include "profile_report.h"
#endif

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

BUILD_ASSERT(DT_HAS_CHOSEN(zmk_battery), "No zmk,battery chosen node");

static const struct device *const battery = DEVICE_DT_GET(DT_CHOSEN(zmk_battery));
static const struct device *const m0110 = DEVICE_DT_GET_ONE(zmk_input_m0110);

static struct low_battery state;

bool low_battery_keys_paused(void) { return state.paused; }

static void check(struct k_work *work) {
    ARG_UNUSED(work);
    struct sensor_value soc;
    int level = -1;

    /* No fetch here: the battery driver samples every minute by itself, and
     * extra samples would speed up its filter. */
    if (device_is_ready(battery) &&
        sensor_channel_get(battery, SENSOR_CHAN_GAUGE_STATE_OF_CHARGE, &soc) == 0) {
        level = soc.val1;
    }

    if (!low_battery_update(&state, level, zmk_usb_is_powered(),
                            CONFIG_M0110_LOW_BATTERY_CUTOFF_PERCENT,
                            CONFIG_M0110_LOW_BATTERY_CUTOFF_SAMPLES)) {
        return;
    }

    if (state.paused) {
        LOG_WRN("Battery at %d%%: pausing keys until USB power", level);
    } else {
        LOG_INF("USB power: resuming keys");
    }
    input_m0110_set_paused(m0110, INPUT_M0110_PAUSE_LOW_BATTERY, state.paused);
#if IS_ENABLED(CONFIG_ZMK_PROFILE_REPORT)
    profile_report_refresh();
#endif
}

static K_WORK_DEFINE(check_work, check);

static void check_timer_fn(struct k_timer *timer) {
    ARG_UNUSED(timer);
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &check_work);
}

static K_TIMER_DEFINE(check_timer, check_timer_fn, NULL);

static int usb_listener(const zmk_event_t *eh) {
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &check_work);
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(low_battery_cutoff, usb_listener);
ZMK_SUBSCRIPTION(low_battery_cutoff, zmk_usb_conn_state_changed);

static int low_battery_cutoff_init(void) {
    k_timer_start(&check_timer, K_SECONDS(CONFIG_ZMK_BATTERY_REPORT_INTERVAL),
                  K_SECONDS(CONFIG_ZMK_BATTERY_REPORT_INTERVAL));
    return 0;
}

SYS_INIT(low_battery_cutoff_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
