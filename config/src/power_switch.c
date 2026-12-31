/*
 * Copyright (c) 2026 M0110 ZMK Driver
 * SPDX-License-Identifier: MIT
 *
 * Use the Control Board's mode switch, P3.05, as a power switch.  High is on.
 * Off cuts the M0110's 5V and turns Bluetooth off.
 */

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include <zmk/ble.h>

#include "input_m0110.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define SWITCH DT_NODELABEL(protocol_switch)

static const struct gpio_dt_spec sw = GPIO_DT_SPEC_GET(SWITCH, gpios);
static const struct device *const m0110 = DEVICE_DT_GET_ONE(zmk_input_m0110);

static void apply(struct k_work *work) {
    ARG_UNUSED(work);
    int on = gpio_pin_get_dt(&sw);

    if (on < 0) {
        LOG_ERR("Failed to read the power switch (%d)", on);
        return;
    }

    LOG_INF("Power switch: %s", on ? "on" : "off");
    input_m0110_set_paused(m0110, INPUT_M0110_PAUSE_SWITCH, !on);

    int err = zmk_ble_set_enabled(on);
    if (err != 0) {
        LOG_WRN("Failed to turn Bluetooth %s (%d)", on ? "on" : "off", err);
    }
}

static K_WORK_DEFINE(apply_work, apply);

/* gpio-keys has already debounced the switch. */
static void switch_moved(struct input_event *evt, void *user_data) {
    ARG_UNUSED(user_data);

    if (evt->type == INPUT_EV_KEY && evt->code == DT_PROP(SWITCH, zephyr_code)) {
        k_work_submit(&apply_work);
    }
}

INPUT_CALLBACK_DEFINE(DEVICE_DT_GET(DT_PARENT(SWITCH)), switch_moved, NULL);

/* gpio-keys reports changes only, so read the switch once at boot too, after
 * the saved settings have loaded and Bluetooth is up. */
static int power_switch_commit(void) {
    k_work_submit(&apply_work);
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(m0110_power_switch, "m0110_power", NULL, NULL, power_switch_commit,
                               NULL);
