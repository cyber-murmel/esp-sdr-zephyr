# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of lib/zsdr/src/zsdr_pfbq.c (the fixed-point channelizer and detector) against the
# float reference bank (tests/common/src/zsdr_pfb_ref.c), on native_sim with the C kernels and on
# the ESP32-P4 with its PIE kernels, built as lib/zsdr/zsdr_pfbq.cmake builds them for the
# apps. On native_sim the benchmark reads the host's clock (tests/common/src/host_clock.c).

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(zsdr_pfbq_unit)

include(${CMAKE_CURRENT_LIST_DIR}/../../../lib/zsdr/zsdr_pfbq.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../common/zsdr_pfb_ref.cmake)
target_sources(app PRIVATE src/main.c)
# The benchmark prints where the cycles go (zsdr_pfbq_prof[]).
set_property(SOURCE ${CMAKE_CURRENT_LIST_DIR}/../../../lib/zsdr/src/zsdr_pfbq.c APPEND PROPERTY
  COMPILE_DEFINITIONS ZSDR_PFBQ_PROFILE)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../common/include)
if(CONFIG_ARCH_POSIX)
  target_sources(native_simulator INTERFACE ${CMAKE_CURRENT_LIST_DIR}/../../common/src/host_clock.c)
endif()
