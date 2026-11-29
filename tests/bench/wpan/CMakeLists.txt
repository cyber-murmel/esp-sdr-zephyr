# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(wpan)

# The ESP32-S3 software radio: USB shell and DFU on the OTG port.
if(CONFIG_USB_DEVICE_STACK_NEXT)
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/common.cmake)
endif()

target_sources(app PRIVATE src/main.c)
target_sources_ifdef(CONFIG_WPAN_SNIFFER app PRIVATE src/sniffer.c src/sniffer_line.c)
# Header-only helpers (app_shell.h) on every board.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../../lib/app_common/include)
