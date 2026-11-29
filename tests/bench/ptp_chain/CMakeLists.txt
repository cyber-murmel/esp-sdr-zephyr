# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_sdr_ptp_chain)

# A software reset (CONFIG_REBOOT, not in this image: no `kernel reboot`, no reset on a fatal error) would have to stop what
# the image runs first, MCUboot being loaded over it: lib/app_common/reboot_s31.cmake wraps it then, and does nothing now.
include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/reboot_s31.cmake)

include(${CMAKE_CURRENT_LIST_DIR}/../../../lib/esp_sdr/place.cmake)

target_sources(app PRIVATE src/main.c src/chain.c src/chain_math.c src/stats.c src/shell.c
  src/pps.c)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../../include)
target_compile_options(app PRIVATE -O2)

# The hook's helpers in IRAM (the hook itself by place.h)
zephyr_linker_sources(RAMFUNC_SECTION ${CMAKE_CURRENT_LIST_DIR}/chain_ram.ld)
