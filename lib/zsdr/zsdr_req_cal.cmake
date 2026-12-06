# SPDX-License-Identifier: GPL-3.0-or-later
#
# The protocol's crystal calibration requests on the library's correction (zsdr_req_cal.h), for an
# app with the radio on its chip: osmosdr, osmosdr (serial variant), MicroPython's local radio.

target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../include)
target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/zsdr_req_cal.c)
