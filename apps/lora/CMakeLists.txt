# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.20.0)

# The S3 boards that transmit or receive keep the crystal calibration (`slora cal`) in settings (ZMS) on the storage
# partition, with the board's starting value in boards/<board>.conf until one is stored. Before find_package, which
# reads the lists; BOARD is not set yet where sysbuild passes it in its cache file or it comes from the environment.
set(lora_board "${BOARD}")
if(NOT lora_board AND DEFINED SYSBUILD_CACHE)
  file(STRINGS "${SYSBUILD_CACHE}" lora_board REGEX "^BOARD:STRING=" LIMIT_COUNT 1)
  string(REGEX REPLACE "^BOARD:STRING=" "" lora_board "${lora_board}")
endif()
if(NOT lora_board)
  set(lora_board "$ENV{BOARD}")
endif()
if(lora_board MATCHES "^(esp32s3_devkitc|xiao_esp32s3)(/|$)")
  list(APPEND EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/calstore.conf)
  list(APPEND EXTRA_DTC_OVERLAY_FILE ${CMAKE_CURRENT_LIST_DIR}/calstore.overlay)
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(lora)

# USB shell and DFU on the OTG port, system thread pinning, crash records.
include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/common.cmake)

target_sources(app PRIVATE src/main.c)
target_sources(app PRIVATE src/cal.c src/cal_math.c)
target_sources_ifdef(CONFIG_APP_LORA_TX app PRIVATE src/s3tx.c)
target_include_directories(app PRIVATE ../../include ../../lib/lora)
