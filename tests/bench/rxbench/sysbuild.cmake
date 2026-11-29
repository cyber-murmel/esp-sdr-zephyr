# SPDX-License-Identifier: GPL-3.0-or-later
#
# MCUboot of this image on the ESP32-S31 (the board's default bootloader): the flash layout and the trimmed
# configuration of apps/multiapp, which every S31 image shares (boards/ or socs/ include the layout too).
include(${CMAKE_CURRENT_LIST_DIR}/../../../lib/app_common/sysbuild/mcuboot_s31.cmake)
