# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20.0)

# The variable was ESDR_FPGA_IMAGE before the rename.
if(DEFINED ENV{ESDR_FPGA_IMAGE})
  message(FATAL_ERROR "ESDR_FPGA_IMAGE is set: the variable is called ZSDR_FPGA_IMAGE now. Rename it.")
endif()

# The bitstream to test: ZSDR_FPGA_IMAGE in the environment, or -DCONFIG_ZSDR_FPGA_IMAGE=.
if(DEFINED ENV{ZSDR_FPGA_IMAGE} AND NOT DEFINED CONFIG_ZSDR_FPGA_IMAGE)
  set(CONFIG_ZSDR_FPGA_IMAGE "$ENV{ZSDR_FPGA_IMAGE}" CACHE STRING "")
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(zsdr_fpga)
target_sources(app PRIVATE src/main.c)
