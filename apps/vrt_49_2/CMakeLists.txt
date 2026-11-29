# SPDX-License-Identifier: GPL-3.0-or-later
#
# The VITA 49.2 radio: on the ESP32-S31 over Ethernet (receive and transmit in one image, one at a time), on the
# ESP32-S3 as the burst stream over USB CDC-NCM (Kconfig, VRT_49_2_VARIANT). The sources of the variant the SoC
# selects and the post-link layout check are in sources.cmake, for this file and for tests/regression/vrt_49_2,
# which builds the S31 variant unmodified as its DUT. See README.rst and doc/s3.rst.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_sdr_vrt_49_2)

include(${CMAKE_CURRENT_LIST_DIR}/sources.cmake)
