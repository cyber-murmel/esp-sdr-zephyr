# SPDX-License-Identifier: GPL-3.0-or-later

zephyr_library()
zephyr_library_sources(zsdr_fpga.c zsdr_fpga_dsp.c)

if(CONFIG_ZSDR_FPGA_IMAGE_EMBEDDED)
  set(gen_dir ${ZEPHYR_BINARY_DIR}/include/generated)
  generate_inc_file_for_target(${ZEPHYR_CURRENT_LIBRARY} ${CONFIG_ZSDR_FPGA_IMAGE}
                               ${gen_dir}/zsdr_fpga_image.inc)
endif()

zephyr_library_sources_ifdef(CONFIG_MIPI_DBI_ZSDR_FPGA mipi_dbi_zsdr_fpga.c)
