/*
 * Copyright (c) 2026 M0110 ZMK Driver
 * SPDX-License-Identifier: MIT
 */

#include "low_battery.h"

bool low_battery_update(struct low_battery *lb, int level, bool on_usb, int cutoff, int samples) {
    if (on_usb) {
        lb->low_count = 0;
        if (lb->paused) {
            lb->paused = false;
            return true;
        }
        return false;
    }

    if (level < 0 || lb->paused) {
        return false;
    }

    if (level > cutoff) {
        lb->low_count = 0;
        return false;
    }

    if (lb->low_count < UINT8_MAX) {
        lb->low_count++;
    }
    if (lb->low_count >= samples) {
        lb->paused = true;
        return true;
    }
    return false;
}
