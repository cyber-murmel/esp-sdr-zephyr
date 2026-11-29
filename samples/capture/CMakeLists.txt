# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_sdr_capture)

# A software reset (CONFIG_REBOOT, not in this image: no `kernel reboot`, no reset on a fatal error) would have to stop what
# the image runs first, MCUboot being loaded over it: lib/app_common/reboot_s31.cmake wraps it then, and does nothing now.
include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/reboot_s31.cmake)

target_sources(app PRIVATE src/main.c)
# The app's placement rules (place.h, esp_sdr_place.h).
target_compile_definitions(app PRIVATE ESP_SDR_PLACE_SCOPE=capture)
