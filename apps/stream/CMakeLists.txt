# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp_stream)

include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/common.cmake)

target_sources(app PRIVATE
  src/main.c
  src/vrt_rx.c
  src/iq_pack.c
  src/transport_udp.c
  src/vrt_tx.c)
target_sources_ifdef(CONFIG_SHELL app PRIVATE src/shell.c)
# Per-sample loops on the stream's critical path.
set_source_files_properties(src/iq_pack.c PROPERTIES COMPILE_OPTIONS -O3)
