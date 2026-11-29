# SPDX-License-Identifier: GPL-3.0-or-later
#
# The half duplex VITA 49.2 radio over Ethernet (receive and transmit in one image, one at a time). The sources
# and the post-link layout check are in sources.cmake, for this file and for tests/regression/vrt_49_2, which
# builds the app unmodified as its DUT. See README.rst.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_sdr_vrt_49_2)

include(${CMAKE_CURRENT_LIST_DIR}/sources.cmake)
