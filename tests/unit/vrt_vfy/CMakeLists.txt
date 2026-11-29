# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of the 80 MS/s check's state machine of apps/vrt_49_2 (rx_verify.c): whose answer counts, with the library's
# esp_sdr_diag16_ring_verify(), the engine's mode and the MAC's hold stubbed so that the test decides when and what the
# thread answers. On native_sim.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(vrt_vfy_unit)

set(APP ${CMAKE_CURRENT_LIST_DIR}/../../../apps/vrt_49_2/src)
target_sources(app PRIVATE
  src/main.c
  ${APP}/rx_verify.c)
target_include_directories(app PRIVATE ${APP} ${CMAKE_CURRENT_LIST_DIR}/../../../include)
target_compile_definitions(app PRIVATE CONFIG_APP_VRT_RX80_VERIFY=1)
