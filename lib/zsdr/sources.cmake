# SPDX-License-Identifier: GPL-3.0-or-later
#
# The library's sources and their flags, for its own build and for apps/multiapp, which builds
# them as modules (CONFIG_ZSDR_AS_EXTENSION). ZSDR_SOURCES: the library. ZSDR_INCLUDES:
# its private include directories. ZSDR_PHY_SOURCES and ZSDR_PHY_DEFINES: the radio's PHY
# without the Wi-Fi driver (CONFIG_ZSDR_PHY_ONLY).

# Upstream ESPARGOS esp-sdr (west project "esp-sdr", see west.yml): only its
# header-only helpers (tuning, LO plan, bandwidth curve) are used.
set(ESP_SDR_UPSTREAM_DIR "${WEST_TOPDIR}/modules/lib/esp-sdr" CACHE PATH
    "Checkout of github.com/ESPARGOS/esp-sdr")
if(NOT EXISTS ${ESP_SDR_UPSTREAM_DIR}/main/common/rx_tuning.h)
  message(FATAL_ERROR "esp-sdr: upstream checkout not found at ${ESP_SDR_UPSTREAM_DIR} "
                      "(west update, or set ESP_SDR_UPSTREAM_DIR)")
endif()

set(zsdr_src ${CMAKE_CURRENT_LIST_DIR}/src)
set(ZSDR_SOURCES ${zsdr_src}/zsdr.c ${zsdr_src}/zsdr_rx.c)
if(CONFIG_SOC_SERIES_ESP32S3)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_tx.c)
endif()
if(CONFIG_SOC_SERIES_ESP32S31)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_s31.c)
endif()
# The arbiter: in the library, but as extensions in the phy module (apps/multiapp), which Wi-Fi shares.
set(ZSDR_ARB_SOURCES)
if(CONFIG_ZSDR_ARB)
  set(ZSDR_ARB_SOURCES ${zsdr_src}/zsdr_arb.c)
  if(NOT CONFIG_ZSDR_AS_EXTENSION)
    list(APPEND ZSDR_SOURCES ${ZSDR_ARB_SOURCES})
  endif()
endif()
if(CONFIG_ZSDR_DIAG16)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_diag16.c ${zsdr_src}/zsdr_dma_ring.c)
endif()
if(CONFIG_ZSDR_S31_HDX)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_hdx.c)
endif()
if(CONFIG_ZSDR_PACED)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_paced.c)
  if(CONFIG_ZSDR_PACED_TX_BLOCK)
    list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_paced_blk.c)
  endif()
endif()
if(CONFIG_ZSDR_TRIG)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_trig.c)
endif()
if(CONFIG_ZSDR_GAPLESS)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_gapless.c)
endif()
if(CONFIG_ZSDR_DIAG)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_diag.c)
endif()
if(CONFIG_ZSDR_REPLAY)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_replay.c)
endif()
if(CONFIG_ZSDR_DMA)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_dma.c)
endif()
if(CONFIG_ZSDR_DUMPRING)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_dumpring.c)
endif()
if(CONFIG_ZSDR_TX)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_tx_stream.c ${zsdr_src}/zsdr_tx_dac.c)
endif()
if(CONFIG_ZSDR_TX_DAC_SIMD)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_pie.S)
endif()
if(CONFIG_ZSDR_RING)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_ring.c ${zsdr_src}/zsdr_ring_fir.S)
endif()
if(CONFIG_ZSDR_RING_FIR)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_ring_dot.S)
endif()
if(CONFIG_ZSDR_RING_STAGE)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_ring_stage.c)
  set_source_files_properties(${zsdr_src}/zsdr_ring_stage.c PROPERTIES COMPILE_OPTIONS "-O2")
endif()
if(CONFIG_ZSDR_CHANCAP)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_chancap.c)
endif()
if(CONFIG_ZSDR_CPU_PROF)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_prof.c)
endif()
if(CONFIG_ZSDR_GAIN_GUARD)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_gain_guard.c)
endif()
if(CONFIG_ZSDR_TEMP)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_temp.c)
endif()
if(CONFIG_ZSDR_CALSTORE)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_calstore.c)
endif()
if(CONFIG_ZSDR_LTE_CAL)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_lte.c)
  # The correlation and demodulation loops.
  set_source_files_properties(${zsdr_src}/zsdr_lte.c PROPERTIES COMPILE_OPTIONS "-O2")
endif()
if(CONFIG_ZSDR_CHANCAP_SIMD)
  list(APPEND ZSDR_SOURCES ${zsdr_src}/zsdr_chancap_pie.S)
endif()
if(CONFIG_ZSDR_TRIG)
  # The snapshot packing loop.
  set_source_files_properties(${zsdr_src}/zsdr_trig.c PROPERTIES COMPILE_OPTIONS "-O3")
endif()
if(CONFIG_ZSDR_PACED AND CONFIG_SOC_SERIES_ESP32S31)
  # The poll's FIR: at 320 cycles a write (250 kS/s x4) the default -Os leaves little slack.
  set_source_files_properties(${zsdr_src}/zsdr_paced.c PROPERTIES COMPILE_OPTIONS "-O2")
endif()
if(CONFIG_ZSDR_GAPLESS)
  # The run's hot path (the default -Os costs it a third of its free time).
  set_source_files_properties(${zsdr_src}/zsdr_gapless.c PROPERTIES COMPILE_OPTIONS "-O2")
endif()
if(CONFIG_ZSDR_CHANCAP)
  # Per-sample loops of the channelizer and the sink.
  set_source_files_properties(${zsdr_src}/zsdr_chancap.c PROPERTIES COMPILE_OPTIONS
                              "-O3;-ffp-contract=fast")
endif()

set(ZSDR_INCLUDES ${ESP_SDR_UPSTREAM_DIR}/main/common)
if(CONFIG_ZSDR_DIAG OR CONFIG_ZSDR_DIAG16)
  # The hal's glue leaves the PARLIO low-level headers out of the include path.
  set(zsdr_hal ${WEST_TOPDIR}/modules/hal/espressif/components/esp_hal_parlio)
  list(APPEND ZSDR_INCLUDES ${zsdr_hal}/include ${zsdr_hal}/${CONFIG_SOC_SERIES}/include)
endif()

# What the hal builds for the PHY when Wi-Fi, BT or 802.15.4 is on.
set(zsdr_hal ${ZEPHYR_HAL_ESPRESSIF_MODULE_DIR})
set(ZSDR_PHY_SOURCES
  ${zsdr_hal}/components/esp_phy/src/phy_init.c
  ${zsdr_hal}/components/esp_phy/src/lib_printf.c
  ${zsdr_hal}/components/esp_phy/src/phy_common.c
  ${zsdr_hal}/components/esp_phy/src/phy_override.c
  ${zsdr_hal}/components/esp_phy/${CONFIG_SOC_SERIES}/phy_init_data.c
)
# Zephyr defines the PHY's options only with a radio driver on.
set(ZSDR_PHY_DEFINES CONFIG_ESP_PHY_MAX_TX_POWER=20)
if(CONFIG_SOC_SERIES_ESP32S3)
  # The USB controller runs from the PLL the PHY calibrates.
  list(APPEND ZSDR_PHY_DEFINES CONFIG_ESP_PHY_ENABLE_USB)
endif()
if(CONFIG_SOC_SERIES_ESP32S31)
  # No PHY task may touch the radio behind a burst: as upstream's firmware.
  list(APPEND ZSDR_PHY_DEFINES CONFIG_ESP_PHY_DISABLE_PLL_TRACK=1)
endif()
