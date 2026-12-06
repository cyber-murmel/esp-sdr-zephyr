# SPDX-License-Identifier: GPL-3.0-or-later
#
# The sources of the variant Kconfig selected (VRT_49_2_VARIANT), in the order the image is linked, and the
# build rules, for the app's own CMakeLists and for tests/regression/vrt_49_2, which builds the S31 variant
# unmodified as its DUT (APPLICATION_CONFIG_DIR is then this directory).

if(CONFIG_VRT_49_2_S3)
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/common.cmake)

  target_sources(app PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src/s3/main.c
    ${CMAKE_CURRENT_LIST_DIR}/src/s3/vrt_rx.c
    ${CMAKE_CURRENT_LIST_DIR}/src/s3/iq_pack.c
    ${CMAKE_CURRENT_LIST_DIR}/src/s3/transport_udp.c
    ${CMAKE_CURRENT_LIST_DIR}/src/s3/vrt_tx.c
    ${CMAKE_CURRENT_LIST_DIR}/src/vrt_cmd.c)
  target_sources_ifdef(CONFIG_SHELL app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/s3/shell.c)
  # Per-sample loops on the stream's critical path.
  set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/src/s3/iq_pack.c PROPERTIES COMPILE_OPTIONS -O3)
elseif(CONFIG_VRT_49_2_S31)
  include(${CMAKE_CURRENT_LIST_DIR}/../../lib/esp_sdr/place.cmake)

  set(txs_dir ${CMAKE_CURRENT_LIST_DIR}/../../lib/esp_sdr/src/txs)
  target_sources(app PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src/main.c
    ${CMAKE_CURRENT_LIST_DIR}/src/mode.c
    ${CMAKE_CURRENT_LIST_DIR}/src/vrt_mode.c
    ${CMAKE_CURRENT_LIST_DIR}/src/net.c
    ${CMAKE_CURRENT_LIST_DIR}/src/vrt_disp.c
    ${CMAKE_CURRENT_LIST_DIR}/src/vrt_cmd.c
    ${CMAKE_CURRENT_LIST_DIR}/src/ctlproto.c
    ${CMAKE_CURRENT_LIST_DIR}/src/netframe.c
    ${CMAKE_CURRENT_LIST_DIR}/src/vrt_pkt.c
    ${CMAKE_CURRENT_LIST_DIR}/src/vrt_cells.c
    ${CMAKE_CURRENT_LIST_DIR}/src/rx_radio.c
    ${CMAKE_CURRENT_LIST_DIR}/src/rx_send.c
    ${CMAKE_CURRENT_LIST_DIR}/src/rx_ctl.c
    ${CMAKE_CURRENT_LIST_DIR}/src/shell.c)
  target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../include)
  # The check of an 80 MS/s run against a burst of the engine, from a thread of its own
  target_sources_ifdef(CONFIG_APP_VRT_RX80_VERIFY app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/rx_verify.c)

  # The transmit mode: the DAC by whole-group flips on CPU 1 (CONFIG_APP_VRT_TX needs SMP)
  if(CONFIG_APP_VRT_TX)
    target_sources(app PRIVATE
      ${CMAKE_CURRENT_LIST_DIR}/src/tx_boot.c
      ${CMAKE_CURRENT_LIST_DIR}/src/tx_shell.c
      ${CMAKE_CURRENT_LIST_DIR}/src/tx_stream.c
      ${CMAKE_CURRENT_LIST_DIR}/src/tx_tone.c
      ${CMAKE_CURRENT_LIST_DIR}/src/tx_sess.c
      ${CMAKE_CURRENT_LIST_DIR}/src/tx_tune.c
      ${txs_dir}/txs_flip.c ${txs_dir}/txs_jit.c ${txs_dir}/txs_credit.c ${txs_dir}/txs_wire.c
      ${txs_dir}/txs_expand.c)
    target_sources_ifdef(CONFIG_APP_VRT_TX_INJECT app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/tx_inject.c)
    target_include_directories(app PRIVATE ${txs_dir})
  else()
    # the session's answers (TXAK) are the dispatcher's, also without the mode
    target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/tx_sess.c)
    target_include_directories(app PRIVATE ${txs_dir})
  endif()

  # The PIE kernel: preprocessed by Zephyr's compiler (the placement macros), assembled by Espressif's
  # assembler (xespv2p2), the rest by Zephyr's.
  if(CONFIG_APP_VRT_TX AND CONFIG_ESP_SDR_TXS_PIE)
    find_program(ESP_AS riscv32-esp-elf-as)
    if(NOT ESP_AS)
      message(FATAL_ERROR "CONFIG_ESP_SDR_TXS_PIE needs riscv32-esp-elf-as (the dev shell has it)")
    endif()
    set(pie_s ${CMAKE_CURRENT_BINARY_DIR}/txs_pie.s)
    set(pie_o ${CMAKE_CURRENT_BINARY_DIR}/txs_pie.o)
    add_custom_command(OUTPUT ${pie_o}
      COMMAND ${CMAKE_C_COMPILER} -E -P -x assembler-with-cpp -imacros ${AUTOCONF_H}
              -I${ZEPHYR_BINARY_DIR}/include/generated -I${CMAKE_CURRENT_LIST_DIR}/../../include
              -o ${pie_s} ${txs_dir}/txs_pie.S
      COMMAND ${ESP_AS} -march=rv32imafc_zicsr_zifencei_xespv2p2 -mabi=ilp32f -o ${pie_o} ${pie_s}
      DEPENDS ${txs_dir}/txs_pie.S ${ZEPHYR_BINARY_DIR}/include/generated/esp_sdr_place_rules.h
      VERBATIM)
    target_sources(app PRIVATE ${pie_o} ${txs_dir}/txs_pie.c)
    set_source_files_properties(${pie_o} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
  endif()

  # The payload sum of the UDP checksum with PIE in the sender on CPU 1, assembled like txs_pie.S
  if(CONFIG_APP_VRT_SUM_PIE)
    find_program(ESP_AS riscv32-esp-elf-as)
    if(NOT ESP_AS)
      message(FATAL_ERROR "CONFIG_APP_VRT_SUM_PIE needs riscv32-esp-elf-as (the dev shell has it)")
    endif()
    set(sum_s ${CMAKE_CURRENT_BINARY_DIR}/sum_pie.s)
    set(sum_o ${CMAKE_CURRENT_BINARY_DIR}/sum_pie.o)
    add_custom_command(OUTPUT ${sum_o}
      COMMAND ${CMAKE_C_COMPILER} -E -P -x assembler-with-cpp -imacros ${AUTOCONF_H}
              -I${ZEPHYR_BINARY_DIR}/include/generated -I${CMAKE_CURRENT_LIST_DIR}/../../include
              -o ${sum_s} ${CMAKE_CURRENT_LIST_DIR}/src/sum_pie.S
      COMMAND ${ESP_AS} -march=rv32imafc_zicsr_zifencei_xespv2p2 -mabi=ilp32f -o ${sum_o} ${sum_s}
      DEPENDS ${CMAKE_CURRENT_LIST_DIR}/src/sum_pie.S ${ZEPHYR_BINARY_DIR}/include/generated/esp_sdr_place_rules.h
      VERBATIM)
    target_sources(app PRIVATE ${sum_o} ${CMAKE_CURRENT_LIST_DIR}/src/sum_pie.c)
    set_source_files_properties(${sum_o} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
  endif()

  # net_buf_unref() and what it calls run on CPU 1, per packet in a transmit run: IRAM, not the flash cache
  if(CONFIG_APP_VRT_TX)
    zephyr_linker_sources(RAMFUNC_SECTION ${CMAKE_CURRENT_LIST_DIR}/ram_netbuf.ld)
  endif()
  # Cold plain data out of group 0 into LP RAM (the shell's output buffer): group 0 is the transmit layout's 128 KiB
  zephyr_linker_sources(RAM_SECTIONS ${CMAKE_CURRENT_LIST_DIR}/hdx_lpram.ld)

  # Everything that writes or owns memory stops before every software reset (lib/app_common/src/reboot_s31.c): the reset resets the CPUs
  # only, and MCUboot's second stage is loaded into TCM groups 1 to 3, where the receive ring, the DAC banks and the MAC's buffers
  # are. sys_arch_reboot() is wrapped at link time. Without it a reset during a run hangs in the ROM's load of MCUboot.
  include(${ZEPHYR_ESP_SDR_ZEPHYR_MODULE_DIR}/lib/app_common/reboot_s31.cmake)

  # What is where, checked after every link: groups 1 and 2 hold only the receive mode's sections
  # (.esp_sdr_hdx_rx, .esp_sdr_ring), PSRAM only where it is safe (a store fault at boot, or CPU 1 and the
  # interrupts reaching it, otherwise), the guard at group 3's foot (scripts/tcm_groups.py --hdx). A failure
  # fails the build.
  add_custom_target(hdx_layout_check ALL
    COMMAND ${CMAKE_COMMAND} -E env READELF=${CMAKE_READELF} ${PYTHON_EXECUTABLE}
            ${CMAKE_CURRENT_LIST_DIR}/../../scripts/tcm_groups.py
            ${ZEPHYR_BINARY_DIR}/${CONFIG_KERNEL_BIN_NAME}.elf --hdx
    VERBATIM)
  add_dependencies(hdx_layout_check ${logical_target_for_zephyr_elf})
  target_compile_options(app PRIVATE -O2)
endif()
