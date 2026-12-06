# SPDX-License-Identifier: GPL-3.0-or-later
#
# The soft LoRa receiver's sources, for its own build and for apps that compile it in.

set(LORA_SOURCES
  ${CMAKE_CURRENT_LIST_DIR}/lora_phy.c
  ${CMAKE_CURRENT_LIST_DIR}/lora_tx.c
)
# One pass over every input sample: the resampler and the FFT are the hot path.
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/lora_phy.c PROPERTIES COMPILE_OPTIONS -O3)
# The transmitter's sample loop runs at the full output rate.
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/lora_tx.c PROPERTIES COMPILE_OPTIONS -O3)
