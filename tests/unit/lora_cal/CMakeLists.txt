# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of apps/lora/src/cal_math.c (the arithmetic of `slora cal run`) on native_sim. The
# module has no Zephyr dependencies, so it is compiled directly as an extra source.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(lora_cal_unit)

set(CAL_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../apps/lora/src)

target_sources(app PRIVATE src/main.c ${CAL_DIR}/cal_math.c)
target_include_directories(app PRIVATE ${CAL_DIR})
