# SPDX-License-Identifier: GPL-3.0-or-later

add_subdirectory_ifdef(CONFIG_ZSDR_FPGA zsdr_fpga)
add_subdirectory_ifdef(CONFIG_LORA_SX128X lora/sx128x)
