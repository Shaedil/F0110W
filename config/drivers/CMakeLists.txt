# Copyright (c) 2024 M0110 ZMK Driver
# SPDX-License-Identifier: MIT

add_subdirectory_ifdef(CONFIG_INPUT_M0110 input)
add_subdirectory_ifdef(CONFIG_ZMK_BATTERY_NPM1300_OCV sensor)
