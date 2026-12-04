# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of lib/lora/lora_phy.c on native_sim: the module has no Zephyr dependencies, so it
# is compiled directly as an extra source instead of through the ESP_SDR_LORA Kconfig library.
# The recordings of tests/host/data/lora (.npz) are converted to raw int8 files in the build
# directory at configure time (gen_vectors.py data, standard library only).

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(lora_phy_unit)

set(PHY_DIR ${CMAKE_CURRENT_LIST_DIR}/../../../lib/lora)
set(REC_SRC ${CMAKE_CURRENT_LIST_DIR}/../../host/data/lora)
set(REC_OUT ${CMAKE_CURRENT_BINARY_DIR}/recordings)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
execute_process(
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/gen_vectors.py data ${REC_SRC} ${REC_OUT}
  RESULT_VARIABLE rec_rc)
if(NOT rec_rc EQUAL 0)
  # the recordings are in the repository: no conversion, no test
  message(FATAL_ERROR "lora_phy: could not convert the recordings of ${REC_SRC}")
endif()

target_sources(app PRIVATE
  src/main.c
  ${PHY_DIR}/lora_phy.c)
target_include_directories(app PRIVATE
  ${PHY_DIR}
  ${CMAKE_CURRENT_LIST_DIR}/../../../include
  ${CMAKE_CURRENT_LIST_DIR}/../../common/include)
target_compile_definitions(app PRIVATE LORA_TEST_DATA="${REC_OUT}")
