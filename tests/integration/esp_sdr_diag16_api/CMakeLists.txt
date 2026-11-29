# SPDX-License-Identifier: GPL-3.0-or-later
#
# Hardware integration test of the S31's gapless ring (esp_sdr_diag16.h). See doc/dev/testing.md.

cmake_minimum_required(VERSION 3.20.0)

# The chip's temperature sensor, which the test logs at each 80 MS/s start
list(APPEND EXTRA_DTC_OVERLAY_FILE ${CMAKE_CURRENT_LIST_DIR}/../../../lib/app_common/dietemp.overlay)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_sdr_diag16_api)

target_sources(app PRIVATE src/main.c)

# The half duplex layout (CONFIG_ESP_SDR_S31_HDX) is checked after every link: groups 1 and 2 hold only the receive
# mode's data and the ring, the ring's descriptors and slab pool are in the former (scripts/tcm_groups.py --hdx).
if(CONFIG_ESP_SDR_S31_HDX)
  add_custom_target(hdx_layout_check ALL
    COMMAND ${CMAKE_COMMAND} -E env READELF=${CMAKE_READELF} ${PYTHON_EXECUTABLE}
            ${CMAKE_CURRENT_LIST_DIR}/../../../scripts/tcm_groups.py
            ${ZEPHYR_BINARY_DIR}/${CONFIG_KERNEL_BIN_NAME}.elf --hdx
    VERBATIM)
  add_dependencies(hdx_layout_check ${logical_target_for_zephyr_elf})
endif()
