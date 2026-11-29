# SPDX-License-Identifier: GPL-3.0-or-later
#
# The osmosdr request core (esdr_req.h) for an app whose backend takes the host's vendor requests.

target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../include)
target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/esdr_req.c)
