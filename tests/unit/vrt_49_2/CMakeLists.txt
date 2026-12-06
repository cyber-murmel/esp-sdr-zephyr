# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of apps/vrt_49_2's plain C parts on native_sim: the mode machine (vrt_mode.c), the
# dispatcher of UDP port 4992 (vrt_disp.c) with the cookie protocol and the transmit session under it,
# fed with datagrams of two hosts (one subscriber owns the board in both directions), and the VITA 49.2
# command packets (vrt_cmd.c, libvrt's encoding).
# The transmit carrier record (tx_tune.c) against a fake radio.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(vrt_49_2_unit)

set(APP ${CMAKE_CURRENT_LIST_DIR}/../../../apps/vrt_49_2/src)
target_sources(app PRIVATE
  src/test_mode.c
  src/test_disp.c
  src/test_cmd.c
  src/test_tune.c
  ${APP}/vrt_mode.c
  ${APP}/vrt_disp.c
  ${APP}/vrt_cmd.c
  ${APP}/ctlproto.c
  ${APP}/tx_sess.c
  ${APP}/tx_tune.c)
target_include_directories(app PRIVATE ${APP} ${CMAKE_CURRENT_LIST_DIR}/../../../include)
