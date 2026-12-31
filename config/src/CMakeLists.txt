# Copyright (c) 2026 M0110 ZMK Driver
# SPDX-License-Identifier: MIT

zephyr_library()
zephyr_library_sources_ifdef(CONFIG_ZMK_BATTERY_REPORT_WHILE_IDLE battery_idle_report.c)
zephyr_library_sources_ifdef(CONFIG_ZMK_PROFILE_REPORT profile_report.c profile_names.c)
zephyr_library_sources_ifdef(CONFIG_M0110_LOW_BATTERY_CUTOFF low_battery.c low_battery_cutoff.c)
zephyr_library_sources_ifdef(CONFIG_M0110_POWER_SWITCH power_switch.c)
zephyr_library_include_directories("${CMAKE_CURRENT_SOURCE_DIR}/../drivers/input")

# <zmk/activity.h> and the event headers live in the main ZMK app
# (APPLICATION_SOURCE_DIR is zmk/app), not on an out-of-tree library's path.
zephyr_library_include_directories("${APPLICATION_SOURCE_DIR}/include")

# The Studio transport needs ZMK's generated protobuf headers, which are only on
# ZMK's own `app` target, so it is built there (as config/clipboard does).
if(CONFIG_ZMK_STUDIO_TRANSPORT_UART_NONBLOCKING)
  target_sources(app PRIVATE studio_uart_transport.c)
endif()
