# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of the S3 build of apps/vrt_49_2 (src/s3/) on native_sim: the datagram handler of
# UDP port 4992 (vrt_tx.c), the receive stream's packets (vrt_rx.c, iq_pack.c) against golden
# bytes captured from the code. The esp_sdr calls, the socket and the transport are stubs that
# record what they were asked.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(vrt_49_2_s3_unit)

set(APP ${CMAKE_CURRENT_LIST_DIR}/../../../apps/vrt_49_2/src/s3)
target_sources(app PRIVATE
  src/test_s3.c
  src/stubs.c
  ${APP}/vrt_tx.c
  ${APP}/vrt_rx.c
  ${APP}/iq_pack.c
  ${APP}/../vrt_cmd.c)
target_include_directories(app PRIVATE ${APP} ${CMAKE_CURRENT_LIST_DIR}/../../../include
  ${CMAKE_CURRENT_LIST_DIR}/src)
# The Kconfig symbols of apps/vrt_49_2/Kconfig.s3 the S3 files read, at their defaults, and the SoC
# series that esp_sdr_tx.h declares the transmit calls for. The socket types in their POSIX names
# (sockaddr_in6, AF_INET6) are net_ip.h's compat mode, which the app gets from its networking.
target_compile_definitions(app PRIVATE
  CONFIG_SOC_SERIES_ESP32S3=1
  CONFIG_NET_NAMESPACE_COMPAT_MODE=1
  CONFIG_APP_TX=1
  CONFIG_APP_FREQ_MHZ=2412
  CONFIG_APP_RX_RATE=6
  CONFIG_APP_RX_BURST_SAMPLES=1404
  CONFIG_APP_RX_SAMPLES_PER_PACKET=352
  CONFIG_APP_RX_STREAM_ID=0x5d5d0001
  CONFIG_APP_TX_UDP_PORT=4992
  CONFIG_APP_TX_RATE=100000)
# vrt_rx.c's context period reads k_uptime_get(): the test sets the time (stubs.c).
zephyr_ld_options(-Wl,--wrap=z_impl_k_uptime_ticks)
