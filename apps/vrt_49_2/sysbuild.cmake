# SPDX-License-Identifier: GPL-3.0-or-later
#
# MCUboot of this image (sysbuild.conf) on the ESP32-S31: the flash layout and the trimmed
# configuration of apps/multiapp, which this image shares with it (boards/ includes the layout
# too): MCUboot at 0x2000 in 56 KB, two 3840 KiB slots, ED25519 verification.
set(mcuboot_DTC_OVERLAY_FILE ${CMAKE_CURRENT_LIST_DIR}/../multiapp/sysbuild/mcuboot_s31.overlay
    CACHE INTERNAL "MCUboot's devicetree overlay")
set(mcuboot_EXTRA_CONF_FILE ${CMAKE_CURRENT_LIST_DIR}/../multiapp/sysbuild/mcuboot_s31.conf
    CACHE INTERNAL "MCUboot's extra Kconfig fragments")
