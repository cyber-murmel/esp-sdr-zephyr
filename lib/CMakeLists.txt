# SPDX-License-Identifier: GPL-3.0-or-later

add_subdirectory_ifdef(CONFIG_ZSDR zsdr)
add_subdirectory_ifdef(CONFIG_ZSDR_IEEE802154 ieee802154)
add_subdirectory_ifdef(CONFIG_ZSDR_LORA lora)
add_subdirectory_ifdef(CONFIG_ZIGBEE_ZNP zigbee)
add_subdirectory_ifdef(CONFIG_ZSDR_BOOT_SELECT boot_select)

# The S31 transmit layout needs no library: a RAM_SECTIONS snippet ahead of the SoC's .noinit.
if(CONFIG_ZSDR_S31_TXMEM)
  zephyr_linker_sources(RAM_SECTIONS ${CMAKE_CURRENT_LIST_DIR}/zsdr/zsdr_txmem_s31.ld)
endif()

# Group 1 free without the library (with it zsdr_bank_s31.ld asserts the same).
if(CONFIG_ZSDR_S31_GROUP1 AND NOT CONFIG_ZSDR AND NOT CONFIG_ZSDR_S31_TXMEM)
  zephyr_linker_sources(SECTIONS ${CMAKE_CURRENT_LIST_DIR}/zsdr/zsdr_group1_s31.ld)
endif()
