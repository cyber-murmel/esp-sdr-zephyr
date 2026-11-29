# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of the osmosdr request core (lib/esdr esdr_req) on native_sim, with the three backends'
# caps and fake ops. The core is linked on its own: the temperature and calibration calls are fakes.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esdr_req_unit)

target_sources(app PRIVATE
  src/main.c
  ${CMAKE_CURRENT_LIST_DIR}/../../../lib/esdr/src/esdr_req.c)
target_include_directories(app PRIVATE
  ${CMAKE_CURRENT_LIST_DIR}/../../../include)
