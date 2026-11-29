# SPDX-License-Identifier: GPL-3.0-or-later
#
# MCUboot of this image (sysbuild.conf) on the ESP32-S31 (nothing on the ESP32-S3): the flash layout and the trimmed
# configuration of apps/multiapp, which every S31 image shares (boards/ includes the layout too).
include(${CMAKE_CURRENT_LIST_DIR}/../../lib/app_common/sysbuild/mcuboot_s31.cmake)
