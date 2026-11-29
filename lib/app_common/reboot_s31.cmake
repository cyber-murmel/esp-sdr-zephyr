# SPDX-License-Identifier: GPL-3.0-or-later
#
# The reset path of an ESP32-S31 image under MCUboot (include() it from the app's CMakeLists.txt, after project()).
# A software reset resets the two CPUs only: the peripherals, the TCM ownership and the DMA go on, and the ROM
# loads MCUboot's second stage into TCM groups 1 to 3 (data from 0x2F03F250, code 0x2F05AB00 to 0x2F065142, the
# loader up to 0x2F0785B0), where an image has its receive ring, the DAC banks, the MAC's buffers. So an image that
# can reset by software (CONFIG_REBOOT: `kernel reboot`, sys_reboot(), and a fatal error with
# CONFIG_RESET_ON_FATAL_ERROR, which selects it) must stop what runs first: sys_arch_reboot() is wrapped at link
# time by src/reboot_s31.c, which stops the dump engine and the DAC reader (esp_sdr_s31_halt()), the diag16 ring and
# the Ethernet MAC, as far as the image has them. Without a software reset there is nothing to wrap.
if(CONFIG_SOC_SERIES_ESP32S31 AND CONFIG_REBOOT)
  set(reboot_c ${CMAKE_CURRENT_LIST_DIR}/src/reboot_s31.c)
  target_sources(app PRIVATE ${reboot_c})
  if(CONFIG_ESP_SDR_DIAG16)
    set(parlio_hal ${WEST_TOPDIR}/modules/hal/espressif/components/esp_hal_parlio)
    set_source_files_properties(${reboot_c} PROPERTIES INCLUDE_DIRECTORIES
      "${parlio_hal}/include;${parlio_hal}/${CONFIG_SOC_SERIES}/include")
  endif()
  zephyr_link_libraries(-Wl,--wrap=sys_arch_reboot)
endif()
