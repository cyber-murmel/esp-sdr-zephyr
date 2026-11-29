# SPDX-License-Identifier: GPL-3.0-or-later
#
# The WHY2025 badge's P4 apps (micropython, pcap, osmosdr_bridge): the C6's image built into the
# P4 image (CONFIG_ESDR_C6_IMAGE, lib/esdr/Kconfig.c6) and the code that keeps the C6 on it
# (esdr_c6_flash.h). Without the option the code is only a restart of the C6.

target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../include)
target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/esdr_c6_flash.c
  ${CMAKE_CURRENT_LIST_DIR}/src/esdr_c6_rom.c)

if(CONFIG_ESDR_C6_IMAGE_EMBEDDED)
  if(NOT EXISTS "${CONFIG_ESDR_C6_IMAGE}")
    message(FATAL_ERROR "CONFIG_ESDR_C6_IMAGE '${CONFIG_ESDR_C6_IMAGE}' does not exist")
  endif()
  # (esdr_c6_image_check() in esdr_c6_rom.c does the same on the first 14 bytes.)
  # The first 16 bytes: the ESP image magic 0xe9 and, as a 16 bit word at byte 12, the chip id 13
  # (ESP32-C6): an image for another chip would be written and never run.
  file(READ "${CONFIG_ESDR_C6_IMAGE}" esdr_c6_head LIMIT 16 HEX)
  string(SUBSTRING "${esdr_c6_head}" 0 2 esdr_c6_magic)
  string(SUBSTRING "${esdr_c6_head}" 24 4 esdr_c6_chip)
  if(NOT esdr_c6_magic STREQUAL "e9" OR NOT esdr_c6_chip STREQUAL "0d00")
    message(FATAL_ERROR "CONFIG_ESDR_C6_IMAGE '${CONFIG_ESDR_C6_IMAGE}' is not an ESP32-C6 image "
            "(magic ${esdr_c6_magic}, chip id word ${esdr_c6_chip}; want e9 and 0d00)")
  endif()
  file(MD5 "${CONFIG_ESDR_C6_IMAGE}" esdr_c6_md5)
  file(SIZE "${CONFIG_ESDR_C6_IMAGE}" esdr_c6_size)
  message(STATUS "C6 image ${CONFIG_ESDR_C6_IMAGE}: ${esdr_c6_size} bytes, MD5 ${esdr_c6_md5}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CONFIG_ESDR_C6_IMAGE}")
  target_compile_definitions(app PRIVATE ESDR_C6_IMAGE_SIZE=${esdr_c6_size}
    "ESDR_C6_IMAGE_MD5=\"${esdr_c6_md5}\"")
  generate_inc_file_for_target(app "${CONFIG_ESDR_C6_IMAGE}"
    ${ZEPHYR_BINARY_DIR}/include/generated/esdr_c6_image.inc)
endif()
