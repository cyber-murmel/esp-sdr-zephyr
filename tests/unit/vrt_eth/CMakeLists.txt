# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of apps/stream_eth: the packetizer (vrt_pkt.c), the staging cells (vrt_cells.c) and the
# frame templates (netframe.c), against libvrt's own encoding, on native_sim.
# -DAPP_SRC=apps/vrt_49_2/src runs the same tests on the merged app's copies of those files (the
# scenario unit.esp_sdr.vrt_eth.vrt_49_2); the default is apps/stream_eth/src.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(vrt_eth_unit)

if(NOT DEFINED APP_SRC)
  set(APP_SRC apps/stream_eth/src)
endif()
set(APP ${CMAKE_CURRENT_LIST_DIR}/../../../${APP_SRC})
target_sources(app PRIVATE
  src/main.c
  ${APP}/vrt_pkt.c
  ${APP}/vrt_cells.c
  ${APP}/ctlproto.c
  ${APP}/netframe.c)
target_include_directories(app PRIVATE ${APP} ${CMAKE_CURRENT_LIST_DIR}/../../../include)
