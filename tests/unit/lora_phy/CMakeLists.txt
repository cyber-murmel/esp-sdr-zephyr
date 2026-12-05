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

# The vector kernels of the S3 as their C models (lora_pie_model.c): the host runs the arithmetic of
# the target, not the portable fallback.
# LORA_PHY_DIF_EMU: the receiver with the data layout of the S3's esp-dsp FFT (natural order in, bit
# reversed out, its twiddle table), the kernel's algorithm in C, to test that layout on the host.
set(PHY_DEFS "LORA_PHY_PIE_KERN;LORA_PHY_PIE_HOST")
set(TEST_DEFS "LORA_PHY_PIE_KERN;LORA_PHY_PIE_HOST")
# LORA_PHY_NO_KERN: the portable loops only (no vector kernels): the scalar front end takes whole
# chunks, so its 64 bit DC update is reached (test_dc_shift_14).
if(LORA_PHY_NO_KERN)
  set(PHY_DEFS "")
  set(TEST_DEFS "")
endif()
if(LORA_PHY_DIF_EMU)
  list(APPEND PHY_DEFS LORA_FFT_DIF_EMU)
  list(APPEND TEST_DEFS LORA_TEST_DIF_EMU)
endif()
# LORA_PHY_FFT_FLOOR (with DIF_EMU): the emulated FFT floors in every stage like the kernel (a bias on
# the lowest bins that the receiver measures and takes off, fft_bias_cal()).
if(LORA_PHY_FFT_FLOOR)
  list(APPEND PHY_DEFS LORA_FFT_FLOOR)
  list(APPEND TEST_DEFS LORA_TEST_FFT_FLOOR)
endif()
set_source_files_properties(${PHY_DIR}/lora_phy.c ${PHY_DIR}/lora_pie_model.c
  PROPERTIES COMPILE_DEFINITIONS "${PHY_DEFS}")
# the test's own copy of lora_peak_find() (natural order spectra) uses the models too
set_source_files_properties(src/main.c
  PROPERTIES COMPILE_DEFINITIONS "${TEST_DEFS}")

target_sources(app PRIVATE
  src/main.c
  ${PHY_DIR}/lora_phy.c
  ${PHY_DIR}/lora_pie_model.c)
target_include_directories(app PRIVATE
  ${PHY_DIR}
  ${CMAKE_CURRENT_LIST_DIR}/../../../include
  ${CMAKE_CURRENT_LIST_DIR}/../../common/include)
target_compile_definitions(app PRIVATE LORA_TEST_DATA="${REC_OUT}")
