# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of lib/zsdr/src/zsdr_c6_rom.c (the ESP32-C6 ROM loader's protocol: SLIP framing,
# request payloads, response parsing, the image check) on native_sim.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(zsdr_c6_flash_unit)

set(common ${CMAKE_CURRENT_LIST_DIR}/../../../lib/zsdr)
target_sources(app PRIVATE src/main.c ${common}/src/zsdr_c6_rom.c)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../../include)
