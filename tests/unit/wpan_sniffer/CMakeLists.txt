# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of tests/bench/wpan/src/sniffer_line.c, the text line of the wpan sniffer (the format of
# Zephyr's samples/net/ieee802154/sniffer). Pure C, compiled in as an extra source.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(wpan_sniffer_unit)

set(REPO ${CMAKE_CURRENT_LIST_DIR}/../../..)

target_sources(app PRIVATE
  src/main.c
  ${REPO}/tests/bench/wpan/src/sniffer_line.c)
target_include_directories(app PRIVATE ${REPO}/tests/bench/wpan/src)
