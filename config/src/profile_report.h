/*
 * Copyright (c) 2026 M0110 ZMK Driver
 * SPDX-License-Identifier: MIT
 */

#pragma once

/* Send the state characteristic again after something outside this module changed it. */
void profile_report_refresh(void);
