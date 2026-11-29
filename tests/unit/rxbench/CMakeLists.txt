# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unit test of tests/bench/rxbench's plain C parts on native_sim: which frames the receive hook takes
# (rxb_parse.h), the lock-free single producer single consumer ring (rxb_ring.h, also with two
# threads), the payload check (rxb_proto.h) and the sequence accounting (rxb_seq.h).

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(rxbench_unit)

target_sources(app PRIVATE src/main.c)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../../tests/bench/rxbench/src)
