/*
 * Copyright (c) 2026 M0110 ZMK Driver
 * SPDX-License-Identifier: MIT
 *
 * Host test for config/src/low_battery.c.
 */

#include <stdio.h>

#include "../config/src/low_battery.h"

static int failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define CUTOFF 5
#define SAMPLES 3

static bool feed(struct low_battery *lb, int level, bool on_usb) {
    return low_battery_update(lb, level, on_usb, CUTOFF, SAMPLES);
}

static void pauses_after_enough_low_readings(void) {
    struct low_battery lb = {0};

    CHECK(!feed(&lb, 6, false));
    CHECK(!feed(&lb, 5, false));
    CHECK(!feed(&lb, 4, false));
    CHECK(!lb.paused);
    CHECK(feed(&lb, 5, false));
    CHECK(lb.paused);
    CHECK(!feed(&lb, 3, false));
    CHECK(lb.paused);
}

static void high_reading_starts_the_count_over(void) {
    struct low_battery lb = {0};

    feed(&lb, 5, false);
    feed(&lb, 5, false);
    feed(&lb, 6, false);
    CHECK(!feed(&lb, 5, false));
    CHECK(!feed(&lb, 5, false));
    CHECK(feed(&lb, 5, false));
}

static void failed_reading_changes_nothing(void) {
    struct low_battery lb = {0};

    feed(&lb, 5, false);
    feed(&lb, 5, false);
    CHECK(!feed(&lb, -1, false));
    CHECK(feed(&lb, 5, false));
}

static void only_usb_resumes(void) {
    struct low_battery lb = {0};

    for (int i = 0; i < SAMPLES; i++) {
        feed(&lb, 2, false);
    }
    CHECK(lb.paused);
    CHECK(!feed(&lb, 40, false));
    CHECK(lb.paused);
    CHECK(feed(&lb, 2, true));
    CHECK(!lb.paused);
    CHECK(!feed(&lb, 2, true));
}

static void never_pauses_on_usb(void) {
    struct low_battery lb = {0};

    for (int i = 0; i < 10; i++) {
        CHECK(!feed(&lb, 0, true));
    }
    CHECK(!lb.paused);
    CHECK(!feed(&lb, 0, false));
    CHECK(!feed(&lb, 0, false));
    CHECK(feed(&lb, 0, false));
}

static void unplug_counts_from_zero(void) {
    struct low_battery lb = {0};

    feed(&lb, 4, false);
    feed(&lb, 4, false);
    feed(&lb, 4, true);
    CHECK(!feed(&lb, 4, false));
    CHECK(!feed(&lb, 4, false));
    CHECK(feed(&lb, 4, false));
}

int main(void) {
    pauses_after_enough_low_readings();
    high_reading_starts_the_count_over();
    failed_reading_changes_nothing();
    only_usb_resumes();
    never_pauses_on_usb();
    unplug_counts_from_zero();

    if (failures) {
        printf("low_battery: %d failure(s)\n", failures);
        return 1;
    }
    printf("low_battery: all scenarios passed\n");
    return 0;
}
