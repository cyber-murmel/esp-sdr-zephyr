# SPDX-License-Identifier: GPL-3.0-or-later
#
# Build-only: the in-tree build of CONFIG_ZSDR_WIFI_SHARED=y with CONFIG_ZSDR_ARB=y (lib/zsdr
# and the Wi-Fi driver in one image, no llext). The coexbench app was the only one before it was removed.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(zsdr_wifi_shared)

target_sources(app PRIVATE src/main.c)
