/*
 * Copyright (c) 2026 M0110 ZMK Driver
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <zephyr/device.h>
#include <zephyr/sys/util.h>

/* Who wants the keyboard off.  It stays off until all of them let go. */
enum input_m0110_pause {
    INPUT_M0110_PAUSE_LOW_BATTERY = BIT(0),
    INPUT_M0110_PAUSE_SWITCH = BIT(1),
};

/*
 * Turn the keyboard's 5V off and keep it off while paused is true.  Does
 * nothing without en-gpios.  The driver thread acts on it within a fraction
 * of a second.
 */
void input_m0110_set_paused(const struct device *dev, enum input_m0110_pause reason, bool paused);
