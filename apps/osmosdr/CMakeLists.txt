# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.20.0)

# ESP32-S31 (USB_HS): the crystal calibration kept in settings on the storage partition, with the die
# temperature. Before find_package, which reads the lists; the variant's Kconfig choice is not known yet,
# and neither is BOARD where sysbuild passes it in its cache file or it comes from the environment.
set(osmosdr_board "${BOARD}")
if(NOT osmosdr_board AND DEFINED SYSBUILD_CACHE)
  file(STRINGS "${SYSBUILD_CACHE}" osmosdr_board REGEX "^BOARD:STRING=" LIMIT_COUNT 1)
  string(REGEX REPLACE "^BOARD:STRING=" "" osmosdr_board "${osmosdr_board}")
endif()
if(NOT osmosdr_board)
  set(osmosdr_board "$ENV{BOARD}")
endif()
if(osmosdr_board MATCHES "^(esp32s31_function_coreboard|ues31s043h800v480c_u)(/|$)")
  list(APPEND EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/../../lib/app_common/calstore.conf)
  list(APPEND EXTRA_DTC_OVERLAY_FILE ${CMAKE_CURRENT_LIST_DIR}/../../lib/app_common/calstore.overlay)
  list(APPEND EXTRA_DTC_OVERLAY_FILE ${CMAKE_CURRENT_LIST_DIR}/../../lib/app_common/dietemp.overlay)
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_sdr_osmosdr)

# The sources of the variant the SoC selects (Kconfig, OSMOSDR_VARIANT).
include(${CMAKE_CURRENT_LIST_DIR}/sources.cmake)
