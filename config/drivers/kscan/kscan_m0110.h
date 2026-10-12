/*
 * Copyright (c) 2026 M0110 ZMK Driver
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <zephyr/device.h>

/*
 * Turn the keyboard's 5V off and keep it off while paused is true.  Does
 * nothing without en-gpios.  The driver thread acts on it within a fraction
 * of a second.
 */
void kscan_m0110_set_paused(const struct device *dev, bool paused);
