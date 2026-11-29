# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_sdr_osmosdr)

include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/common.cmake)
# The crystal calibration requests on the library (ESDR_REQ_GET_CAL here).
include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/esdr/esdr_cal.cmake)

target_sources(app PRIVATE
  src/main.c
  src/sdr.c
  src/shell.c
  src/usb_sdr.c)
set_source_files_properties(src/sdr.c PROPERTIES COMPILE_OPTIONS "-O3;-ffp-contract=fast")
