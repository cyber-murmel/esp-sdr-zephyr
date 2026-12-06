# SPDX-License-Identifier: GPL-3.0-or-later
#
# The float channelizer and detector (zsdr_pfb_ref.h), the reference of the P4's fixed-point
# bank, for a unit test: built at -O2 with multiply-adds fused, with the prototype design
# (lib/zsdr/zsdr_pfb.cmake).

include(${ZEPHYR_ZSDR_MODULE_DIR}/lib/zsdr/zsdr_pfb.cmake)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/include
  ${CMAKE_CURRENT_LIST_DIR}/../../lib/zsdr/src)
target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/zsdr_pfb_ref.c)
set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/src/zsdr_pfb_ref.c PROPERTIES
  COMPILE_OPTIONS "-O2;-ffp-contract=fast")
