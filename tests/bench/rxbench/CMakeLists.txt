# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_sdr_rxbench)

# A software reset (CONFIG_REBOOT, not in this image: no `kernel reboot`, no reset on a fatal error) would have to stop what
# the image runs first, MCUboot being loaded over it: lib/app_common/reboot_s31.cmake wraps it then, and does nothing now.
include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/reboot_s31.cmake)

include(${CMAKE_CURRENT_LIST_DIR}/../../../lib/esp_sdr/place.cmake)

target_sources(app PRIVATE src/main.c src/rxb.c src/shell.c)
target_sources_ifdef(CONFIG_ESP_SDR_S31_TXMEM app PRIVATE src/canary.c)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../../include)
target_compile_options(app PRIVATE -O2)
