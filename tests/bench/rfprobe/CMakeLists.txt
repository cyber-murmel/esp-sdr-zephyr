# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.20.0)

# The crystal calibration ("probe cal") kept in settings on the storage partition, with the
# die temperature ("probe temp"). Not the settings volume on the ESP32-C5-Zero: its SRAM has
# no room for it beside the calibration's work memory (its board file keeps the sensor).
if(NOT BOARD MATCHES "^waveshare_esp32c5_zero")
  list(APPEND EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/../../../lib/app_common/calstore.conf)
  list(APPEND EXTRA_DTC_OVERLAY_FILE ${CMAKE_CURRENT_LIST_DIR}/../../../lib/app_common/calstore.overlay)
endif()
list(APPEND EXTRA_DTC_OVERLAY_FILE ${CMAKE_CURRENT_LIST_DIR}/../../../lib/app_common/dietemp.overlay)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_sdr_rfprobe)

# A software reset (CONFIG_REBOOT, not in this image: no `kernel reboot`, no reset on a fatal error) would have to stop what
# the image runs first, MCUboot being loaded over it: lib/app_common/reboot_s31.cmake wraps it then, and does nothing now.
include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/reboot_s31.cmake)

# The ESP32-S3: USB shell and DFU on the OTG port.
if(CONFIG_USB_DEVICE_STACK_NEXT)
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/common.cmake)
endif()

# multiapp's stage macros (include/multiapp/stage.h): plain calls in this standalone build.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../../apps/multiapp/include)

target_sources(app PRIVATE src/main.c)
if(CONFIG_SOC_SERIES_ESP32S3)
  target_sources(app PRIVATE src/i2sbench.c)
  target_sources_ifdef(CONFIG_ESP_SDR_DMA app PRIVATE src/dmabench.c)
endif()
