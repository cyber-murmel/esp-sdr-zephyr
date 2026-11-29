# SPDX-License-Identifier: GPL-3.0-or-later
#
# MCUboot of an image on an ESP32-S31 board (include() it from the app's sysbuild.cmake): the flash layout
# and the trimmed configuration of apps/multiapp, which every S31 image shares with it: MCUboot at 0x2000 in
# 56 KB, two 3840 KiB slots, ED25519 verification (Kconfig.s31, or the app's sysbuild.conf). The app's board
# overlay includes the same layout (apps/multiapp/boards/partitions_s31.dtsi): MCUboot and the image must
# agree on it.
if(BOARD_QUALIFIERS MATCHES "esp32s31")
  set(mcuboot_DTC_OVERLAY_FILE ${CMAKE_CURRENT_LIST_DIR}/../../multiapp/sysbuild/mcuboot_s31.overlay
      CACHE INTERNAL "MCUboot's devicetree overlay")
  set(mcuboot_EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/../../multiapp/sysbuild/mcuboot_s31.conf
      CACHE INTERNAL "MCUboot's extra Kconfig fragments")
endif()
