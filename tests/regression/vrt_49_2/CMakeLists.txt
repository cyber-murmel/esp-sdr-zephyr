# SPDX-License-Identifier: GPL-3.0-or-later
#
# Hardware regression test of the half duplex VITA 49.2 image over Ethernet (pytest/test_vrt_49_2.py, see
# doc/dev/testing.md). The DUT image is the apps/vrt_49_2 application, unmodified: the test's job is to regress
# what that application ships (the default scenario). Its sources come from there through its sources.cmake,
# APPLICATION_CONFIG_DIR points Zephyr's board-aware config lookup at that directory (prj.conf, boards/), and
# KCONFIG_ROOT its Kconfig, as for stream_gapless. The scenarios build with sysbuild and MCUboot as the app ships
# (sysbuild.cmake, sysbuild.conf here, which are the app's), and `kernel reboot` has to come back through it.

cmake_minimum_required(VERSION 3.20.0)

set(VRT_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../apps/vrt_49_2)
set(APPLICATION_CONFIG_DIR ${VRT_DIR})
set(KCONFIG_ROOT ${VRT_DIR}/Kconfig)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(vrt_49_2_regression)

include(${VRT_DIR}/sources.cmake)
