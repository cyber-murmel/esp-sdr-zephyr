# SPDX-License-Identifier: GPL-3.0-or-later
#
# Two-board hardware regression test of the LO tuning (pytest/test_lo_tuning.py, see
# doc/dev/testing.md): the ESP32-S3 transmits tones, the ESP32-C6 captures them. The DUT image is
# the tests/bench/rfprobe application, unmodified, as ieee802154_link builds tests/bench/wpan: src/main.c by
# path, APPLICATION_CONFIG_DIR and KCONFIG_ROOT pointing Zephyr's board-aware config lookup at
# the app. Only sysbuild.conf is a copy: sysbuild looks it up here, before this file runs
# (VERSION links the repository's, as the app's does).

cmake_minimum_required(VERSION 3.20.0)

set(RFPROBE_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../tests/bench/rfprobe)
set(APPLICATION_CONFIG_DIR ${RFPROBE_DIR})
set(KCONFIG_ROOT ${RFPROBE_DIR}/Kconfig)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(lo_tuning_regression)

# ESP32-S3: USB shell and DFU on the OTG port, as in the app's own CMakeLists.
if(CONFIG_USB_DEVICE_STACK_NEXT)
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/common.cmake)
endif()

target_sources(app PRIVATE ${RFPROBE_DIR}/src/main.c)
# As tests/bench/rfprobe/CMakeLists.txt: multiapp's stage macros, and the S3's "probe i2s" and
# "probe dma" benches that main.c calls.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../../apps/multiapp/include)
if(CONFIG_SOC_SERIES_ESP32S3)
  target_sources(app PRIVATE ${RFPROBE_DIR}/src/i2sbench.c)
  target_sources_ifdef(CONFIG_ESP_SDR_DMA app PRIVATE ${RFPROBE_DIR}/src/dmabench.c)
endif()
