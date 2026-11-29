# SPDX-License-Identifier: GPL-3.0-or-later

if(BOARD_QUALIFIERS MATCHES "esp32p4")
  # sysbuild/mcuboot.overlay gives MCUboot the S3 boards' flash layout; the ESP32-P4 boards
  # have their own. Their radio is an ESP32-C6 behind a link: no radio.conf.
  set(mcuboot_DTC_OVERLAY_FILE ${CMAKE_CURRENT_LIST_DIR}/sysbuild/mcuboot_p4.overlay
      CACHE INTERNAL "MCUboot's devicetree overlay")
elseif(BOARD_QUALIFIERS MATCHES "esp32s31")
  # The same flash layout as the P4 boards (the VIEWE board's overlay includes it), and MCUboot as
  # every S31 image has it: apps/multiapp's trimmed configuration for ED25519 in its 56 KB
  # (Kconfig.sysbuild picks the signature type). The radio on the chip without the Wi-Fi driver.
  set(mcuboot_DTC_OVERLAY_FILE ${CMAKE_CURRENT_LIST_DIR}/sysbuild/mcuboot_p4.overlay
      CACHE INTERNAL "MCUboot's devicetree overlay")
  set(mcuboot_EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/../../lib/app_common/sysbuild/mcuboot_s31.conf
      CACHE INTERNAL "MCUboot's extra Kconfig fragments")
  set(${DEFAULT_IMAGE}_EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/radio_phy.conf
      CACHE INTERNAL "the radio on the chip")
else()
  # The radio on the chip (CMakeLists.txt adds radio.conf itself without sysbuild, where it
  # knows the board).
  set(${DEFAULT_IMAGE}_EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/radio.conf
      CACHE INTERNAL "the radio on the chip")
endif()
