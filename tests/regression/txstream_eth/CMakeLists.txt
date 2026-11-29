# SPDX-License-Identifier: GPL-3.0-or-later
#
# Hardware regression test of the transmit stream over Ethernet (pytest/test_txstream_eth.py, see
# doc/dev/testing.md). The DUT image is the apps/txstream_eth application, unmodified: the test's
# job is to regress what that application ships. Its sources come from there through its
# sources.cmake, APPLICATION_CONFIG_DIR points Zephyr's board-aware config lookup at that
# directory (prj.conf, boards/), and KCONFIG_ROOT its Kconfig, as for stream_gapless.

cmake_minimum_required(VERSION 3.20.0)

set(TXS_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../apps/txstream_eth)
set(APPLICATION_CONFIG_DIR ${TXS_DIR})
set(KCONFIG_ROOT ${TXS_DIR}/Kconfig)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(txstream_eth_regression)

include(${TXS_DIR}/sources.cmake)
