/*
 * Copyright (c) 2026 M0110 ZMK Driver
 * SPDX-License-Identifier: MIT
 *
 * When to turn the M0110 off for a low battery.  No Zephyr headers, so
 * tests/low_battery_test.c can run it on the host.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

struct low_battery {
    uint8_t low_count;
    bool paused;
};

/*
 * Feed one battery reading.  level is a percentage, or negative if the
 * reading failed.  Pauses after `samples` readings in a row at or below
 * `cutoff` while off USB, and resumes only on USB, since the cell reads a
 * little higher once the load is gone.  Returns true when paused changed.
 */
bool low_battery_update(struct low_battery *lb, int level, bool on_usb, int cutoff, int samples);

/* True while low_battery_cutoff.c has the M0110 turned off. */
bool low_battery_keys_paused(void);
