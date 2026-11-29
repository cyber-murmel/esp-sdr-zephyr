# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_sdr_usb_bulk_iq)

# Zephyr's sample USB device setup (descriptors, configuration, the classes this image has).
include(${ZEPHYR_BASE}/samples/subsys/usb/common/common.cmake)

# Keeps the USB threads on CPU 0, away from the receive ring on CPU 1 (app_cpu.h).
target_include_directories(app PRIVATE
  ${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/include)
target_sources(app PRIVATE
  ${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/src/app_cpu.c
  src/main.c
  src/usb_iq.c)
