# SPDX-License-Identifier: GPL-3.0-or-later
#
# MCUboot of the DUT image, as the app ships it: the app's own sysbuild.cmake (the flash layout, MCUboot's overlay and
# trimmed configuration). Its sysbuild.conf (MCUboot on, ED25519 and the development key) is linked here, ./sysbuild.conf:
# sysbuild reads that one from the application directory, which is this one.
include(${CMAKE_CURRENT_LIST_DIR}/../../../apps/vrt_49_2/sysbuild.cmake)
