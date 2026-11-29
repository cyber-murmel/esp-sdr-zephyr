# SPDX-License-Identifier: GPL-3.0-or-later
#
# The sources of the variant Kconfig selected, in the order the image is linked.

if(CONFIG_OSMOSDR_USB_FS)
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/common.cmake)
  # The crystal calibration requests on the library (ESDR_REQ_GET_CAL here).
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/esdr/esdr_cal.cmake)
  # The vendor requests' decoding and checks (esdr_req.h).
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/esdr/esdr_req.cmake)

  target_sources(app PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src/main.c
    ${CMAKE_CURRENT_LIST_DIR}/src/sdr.c
    ${CMAKE_CURRENT_LIST_DIR}/src/shell.c
    ${CMAKE_CURRENT_LIST_DIR}/src/usb_sdr.c)
  set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/src/sdr.c PROPERTIES COMPILE_OPTIONS "-O3;-ffp-contract=fast")
elseif(CONFIG_OSMOSDR_USB_HS)
  # A software reset (CONFIG_REBOOT, not in this image: no `kernel reboot`, no reset on a fatal error) would have to stop what
  # the image runs first, MCUboot being loaded over it: lib/app_common/reboot_s31.cmake wraps it then, and does nothing now.
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/reboot_s31.cmake)

  include(${ZEPHYR_BASE}/samples/subsys/usb/common/common.cmake)

  # The USB function and the protocol are the USB_FS variant's.
  target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src ${CMAKE_CURRENT_LIST_DIR}/../../include)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/hs/main.c ${CMAKE_CURRENT_LIST_DIR}/src/usb_sdr.c
    ${CMAKE_CURRENT_LIST_DIR}/src/usb_start.c)
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/esdr/esdr_cal.cmake)
  # The vendor requests' decoding and checks (esdr_req.h).
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/esdr/esdr_req.cmake)
elseif(CONFIG_OSMOSDR_BRIDGE)
  include(${ZEPHYR_BASE}/samples/subsys/usb/common/common.cmake)

  # The USB function and the protocol are the USB_FS variant's.
  target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src ${CMAKE_CURRENT_LIST_DIR}/../../include)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/bridge/main.c ${CMAKE_CURRENT_LIST_DIR}/src/usb_sdr.c
    ${CMAKE_CURRENT_LIST_DIR}/src/usb_start.c)
  # The radio over SDIO, shared with the MicroPython app.
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/esdr/esdr_sdio_host.cmake)
  # The gapless stream's channelizer (ESDR_REQ_SET_CHANNELIZER), and the CPU clock.
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/esdr/esdr_pfbq.cmake)
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/app_clock.cmake)
  # Cycle counts of the channelizer's kernels (esdr_pfbq_prof[]) for ESDR_REQ_SET_CHANNELIZER's
  # statistics.
  set_property(SOURCE ${CMAKE_CURRENT_LIST_DIR}/../../lib/esdr/src/esdr_pfbq.c APPEND PROPERTY
    COMPILE_DEFINITIONS ESDR_PFBQ_PROFILE)
elseif(CONFIG_OSMOSDR_SERIAL)
  # The protocol header is the USB_FS variant's; the crystal calibration requests (ESDR_REQ_GET_CAL,
  # ESDR_REQ_SET_CAL) are the shared ones. No settings store here: the WHY2025 badge's C6 has no
  # RAM for one beside its gapless ring, its P4 keeps the record (apps/micropython's ltecal).
  target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../include)
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/esdr/esdr_cal.cmake)
  # The vendor requests' decoding and checks (esdr_req.h).
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/esdr/esdr_req.cmake)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/serial/main.c)
  target_sources_ifdef(CONFIG_APP_LINK_SDIO app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/serial/link_sdio.c)
  target_sources_ifdef(CONFIG_APP_FW_UPDATE app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/serial/fw_update.c)
endif()
