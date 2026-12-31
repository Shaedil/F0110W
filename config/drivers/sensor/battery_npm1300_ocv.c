/*
 * Copyright (c) 2026 M0110 ZMK Driver
 * SPDX-License-Identifier: MIT
 *
 * Battery level from the cell voltage the nPM1300 measures.  See
 * battery_estimator.c for the maths.
 */

#define DT_DRV_COMPAT zmk_battery_npm1300_ocv

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/sensor/npm13xx_charger.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "battery_estimator.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

BUILD_ASSERT(DT_INST_PROP_LEN(0, ocv_capacity_table_0) == BATTERY_ESTIMATOR_OCV_POINTS,
             "ocv-capacity-table-0 must have 11 entries, 0% to 100% in 10% steps");

#define SAMPLE_MS (60 * 1000)
#define VBUS_PRESENT BIT(0)
#define CHARGING (BIT(2) | BIT(3) | BIT(4)) /* trickle, constant current, constant voltage */

/*
 * The boost for the M0110 draws from the same node the charger feeds, so the
 * charger can miss the end of a charge and stop on its safety timer.  Restart
 * it once the cell has dropped this far.  Below the lower limit a cell is
 * faulty or flat, and the charger's own rules decide.
 */
#define RESTART_BELOW_UV 4000000
#define RESTART_ABOVE_UV 3500000

/* Lower than any protected cell goes, so VBAT is not wired up. */
#define NO_CELL_UV 2500000

static const struct device *const charger = DEVICE_DT_GET(DT_INST_PHANDLE(0, charger));

static const struct battery_estimator_config estimator_config = {
    .ocv_uv = DT_INST_PROP(0, ocv_capacity_table_0),
    .charger_offset_uv = DT_INST_PROP(0, charge_offset_microvolt),
    .max_rise_mpct_per_hour =
        (int32_t)((int64_t)DT_INST_PROP(0, constant_charge_current_max_microamp) * 100000 /
                  DT_INST_PROP(0, charge_full_design_microamp_hours)),
};

static struct battery_estimator est;
static K_MUTEX_DEFINE(lock);

static void background_sample(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(background_work, background_sample);

static void restart_charger(int32_t cell_uv) {
    const struct sensor_value on = {.val1 = 1};
    struct sensor_value status;

    if (cell_uv >= RESTART_BELOW_UV || cell_uv < RESTART_ABOVE_UV) {
        return;
    }

    if (sensor_channel_get(charger, SENSOR_CHAN_NPM13XX_CHARGER_STATUS, &status) != 0 ||
        (status.val1 & CHARGING) != 0) {
        return;
    }

    /* Clears the charger's errors and enables it.  Its temperature limits still apply. */
    int rc = sensor_attr_set(charger, SENSOR_CHAN_GAUGE_DESIRED_CHARGING_CURRENT,
                             SENSOR_ATTR_CONFIGURATION, &on);
    LOG_INF("USB in but not charging: restarted the charger (%d)", rc);
}

/* Call with the lock held. */
static int sample(void) {
    struct sensor_value volts;
    struct sensor_value vbus;
    int rc = sensor_sample_fetch(charger);

    if (rc == 0) {
        rc = sensor_channel_get(charger, SENSOR_CHAN_GAUGE_VOLTAGE, &volts);
    }
    if (rc == 0) {
        rc = sensor_channel_get(charger, SENSOR_CHAN_NPM13XX_CHARGER_VBUS_STATUS, &vbus);
    }
    if (rc != 0) {
        LOG_ERR("Failed to read the nPM1300: %d", rc);
        return rc;
    }

    int32_t cell_uv = volts.val1 * 1000000 + volts.val2;

    if (cell_uv < NO_CELL_UV) {
        /* Start over when a cell appears, or its level would climb from 0%. */
        battery_estimator_init(&est, &estimator_config);
        return -ENODATA;
    }

    bool on_usb = (vbus.val1 & VBUS_PRESENT) != 0;

    if (on_usb && DT_PROP(DT_INST_PHANDLE(0, charger), charging_enable)) {
        restart_charger(cell_uv);
    }

    battery_estimator_update(&est, cell_uv, on_usb, k_uptime_get());
    LOG_DBG("VBAT %d mV => %d.%03d%%", cell_uv / 1000, est.soc_mpct / 1000, est.soc_mpct % 1000);

    return 0;
}

/* ZMK stops asking while idle, and a cable usually goes in while nobody types. */
static void background_sample(struct k_work *work) {
    ARG_UNUSED(work);

    k_mutex_lock(&lock, K_FOREVER);
    if (!est.primed || k_uptime_get() - est.at_ms >= SAMPLE_MS) {
        (void)sample();
    }
    k_mutex_unlock(&lock);

    k_work_schedule(&background_work, K_MSEC(SAMPLE_MS));
}

static int npm1300_ocv_sample_fetch(const struct device *dev, enum sensor_channel chan) {
    ARG_UNUSED(dev);

    if (chan != SENSOR_CHAN_GAUGE_VOLTAGE && chan != SENSOR_CHAN_GAUGE_STATE_OF_CHARGE &&
        chan != SENSOR_CHAN_ALL) {
        return -ENOTSUP;
    }

    k_mutex_lock(&lock, K_FOREVER);
    int rc = sample();
    k_mutex_unlock(&lock);

    return rc;
}

static int npm1300_ocv_channel_get(const struct device *dev, enum sensor_channel chan,
                                   struct sensor_value *val) {
    ARG_UNUSED(dev);

    if (!est.primed) {
        return -ENODATA;
    }

    switch (chan) {
    case SENSOR_CHAN_GAUGE_VOLTAGE:
        val->val1 = est.cell_uv / 1000000;
        val->val2 = est.cell_uv % 1000000;
        break;

    case SENSOR_CHAN_GAUGE_STATE_OF_CHARGE:
        val->val1 = CLAMP((est.soc_mpct + 500) / 1000, 0, 100);
        val->val2 = 0;
        break;

    default:
        return -ENOTSUP;
    }

    return 0;
}

static DEVICE_API(sensor, npm1300_ocv_api) = {
    .sample_fetch = npm1300_ocv_sample_fetch,
    .channel_get = npm1300_ocv_channel_get,
};

static int npm1300_ocv_init(const struct device *dev) {
    ARG_UNUSED(dev);

    battery_estimator_init(&est, &estimator_config);

    if (!device_is_ready(charger)) {
        LOG_ERR("nPM1300 not ready");
        return -ENODEV;
    }

    k_work_schedule(&background_work, K_MSEC(SAMPLE_MS));
    return 0;
}

DEVICE_DT_INST_DEFINE(0, npm1300_ocv_init, NULL, NULL, NULL, POST_KERNEL,
                      CONFIG_SENSOR_INIT_PRIORITY, &npm1300_ocv_api);
