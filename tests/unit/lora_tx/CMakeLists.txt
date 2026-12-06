# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of lib/lora/lora_tx.c on native_sim. The module has no Zephyr dependencies, so it is
# compiled directly as an extra source, together with the host receiver lora_phy.c (portable
# loops, no vector kernels) that the loopback cases feed.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(lora_tx_unit)

set(PHY_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../lib/lora)

target_sources(app PRIVATE
  src/main.c
  ${PHY_DIR}/lora_tx.c
  ${PHY_DIR}/lora_phy.c)
target_include_directories(app PRIVATE
  ${PHY_DIR}
  ${CMAKE_CURRENT_LIST_DIR}/../../../include
  ${CMAKE_CURRENT_LIST_DIR}/../../common/include)
