# SPDX-License-Identifier: GPL-3.0-or-later

# The zsdr module: the radio and the board, for the gnuradio shim. The ESP32-C5's (no display,
# no PSRAM) is zsdr_c5.c; the ESP32-P4's (its radio is the WHY2025 badge's ESP32-C6, over a
# link), the classic ESP32's and the ESP32-S31's (bursts from the radio on the chip) are
# zsdr_mp_radio.c; all have the board functions (zsdr_board.c) and the packet modem (zsdr_fsk.c,
# zsdr_link.c).
add_library(usermod_zsdr INTERFACE)
if(CONFIG_SOC_SERIES_ESP32C5)
  target_sources(usermod_zsdr INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_c5.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_board.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_fsk.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_link.c)
elseif(CONFIG_SOC_SERIES_ESP32P4 OR CONFIG_SOC_SERIES_ESP32 OR CONFIG_SOC_SERIES_ESP32S31)
  target_sources(usermod_zsdr INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_mp_radio.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_mp_lte.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_chan.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_board.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_gui.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_scan.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_wf.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_fsk.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_link.c)
  # The crash records of lib/app_common, built on the P4 (common.cmake).
  if(CONFIG_SOC_SERIES_ESP32P4)
    target_sources(usermod_zsdr INTERFACE ${CMAKE_CURRENT_LIST_DIR}/zsdr_crash.c)
  endif()
  # zsdr_dsp.h (zsdr_gui.c): the library itself (CONFIG_ZSDR) is not built on the P4;
  # the link's protocol is include/zsdr/zsdr_proto.h.
  target_include_directories(usermod_zsdr INTERFACE ${CMAKE_CURRENT_LIST_DIR}/../../../include)
else()
  target_sources(usermod_zsdr INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/modzsdr.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_crash.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_board.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_mp_rx.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_mp_tx.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_gui.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_scan.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_wf.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_fsk.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_link.c)
  # The Scan app's FFT on the S3's vector unit: esp-dsp's kernel, which the app's build adds
  # (lib/app_common/esp_dsp.cmake), and zsdr_xtensa.h.
  target_sources(usermod_zsdr INTERFACE ${CMAKE_CURRENT_LIST_DIR}/zsdr_scan_pie.c)
  target_include_directories(usermod_zsdr INTERFACE ${CMAKE_CURRENT_LIST_DIR}/../../../include)
endif()
# The Pcap app's packet capture (zsdr_pcap.c) on every port but the C5's (no PSRAM) and an S3's
# without the ring's decimation by 4 (its only rates for packets, zsdr.PACKET_RATES; the
# standalone image has no room for it): apps/pcap's
# decoders, records and pcapng writer, plain C at -O2 as there, and the table's dissector
# (zsdr_pcap_dissect.c, pcap_view.py's in C); the 802.15.4 PHY of
# lib/ieee802154 (no radio needed) unless the firmware links the library itself (in multiapp the
# library is a module of its own, which MicroPython does not load), the Bluetooth LE whitening
# and CRC the vendored Ubertooth tables.
if(NOT CONFIG_SOC_SERIES_ESP32C5 AND (NOT CONFIG_SOC_SERIES_ESP32S3 OR CONFIG_ZSDR_RING_BOX4))
  set(ZSDR_PCAP_DIR ${CMAKE_CURRENT_LIST_DIR}/../../pcap/src)
  set(ZSDR_PCAP_DSP
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_pcap_core.c
    ${CMAKE_CURRENT_LIST_DIR}/zsdr_pcap_dissect.c
    ${ZSDR_PCAP_DIR}/dec_ble.c
    ${ZSDR_PCAP_DIR}/dec_wpan.c
    ${ZSDR_PCAP_DIR}/dec_generic.c
    ${ZSDR_PCAP_DIR}/refine.c
    ${ZSDR_PCAP_DIR}/records.c
    ${ZSDR_PCAP_DIR}/pcapng.c
    ${CMAKE_CURRENT_LIST_DIR}/../../../lib/bluetooth_le/bluetooth_le.c)
  if(NOT CONFIG_ZSDR_IEEE802154 OR CONFIG_ZSDR_AS_EXTENSION)
    list(APPEND ZSDR_PCAP_DSP ${CMAKE_CURRENT_LIST_DIR}/../../../lib/ieee802154/ieee154_phy.c)
  endif()
  target_sources(usermod_zsdr INTERFACE ${CMAKE_CURRENT_LIST_DIR}/zsdr_pcap.c ${ZSDR_PCAP_DSP})
  set_source_files_properties(${ZSDR_PCAP_DSP} PROPERTIES COMPILE_OPTIONS "-O2")
  target_include_directories(usermod_zsdr INTERFACE ${ZSDR_PCAP_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/../../../lib/bluetooth_le
    ${CMAKE_CURRENT_LIST_DIR}/../../../include)
endif()
# The sampling profiler (zsdr.prof_start()).
if(CONFIG_APP_PROF)
  target_sources(usermod_zsdr INTERFACE ${CMAKE_CURRENT_LIST_DIR}/zsdr_mp_prof.c)
  # With SMP it times who holds irq_lock()'s global lock on CPU 0.
  if(CONFIG_SMP)
    zephyr_link_libraries(-Wl,--wrap=z_smp_global_lock -Wl,--wrap=z_smp_global_unlock)
  endif()
endif()
# The MCH2022 badge's FPGA (drivers/zsdr_fpga): the fpga module.
if(CONFIG_ZSDR_FPGA)
  target_sources(usermod_zsdr INTERFACE ${CMAKE_CURRENT_LIST_DIR}/zsdr_fpga.c)
endif()
# app_crash.h of lib/app_common.
target_include_directories(usermod_zsdr INTERFACE ${CMAKE_CURRENT_LIST_DIR}
  ${CMAKE_CURRENT_LIST_DIR}/../../../lib/app_common/include
  ${CMAKE_CURRENT_LIST_DIR}/../../../include)
target_link_libraries(usermod INTERFACE usermod_zsdr)
