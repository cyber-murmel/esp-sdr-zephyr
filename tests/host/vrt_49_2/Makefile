# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of the host tools of the half duplex VITA 49.2 image (apps/vrt_49_2/tools, built from there):
#   make test       build test_unpack (the receive tools' sample layouts) and test_tx (the transmit
#                   sender's protocol and pacing against a simulated board) with
#                   -fsanitize=address,undefined and run them, then loopback_tx.sh
#   make rx-test    build vrt_udp and vrt_fake (LIBVRT=<libvrt directory>) and run loopback_rx.sh
#   make unit       only test_unpack and test_tx
#   SAN=            builds the tests without the sanitizers (a nix shell without their runtime)
# Plain gcc, no library but libc, libm and pthreads. OUT=dir puts the binaries elsewhere.
OUT ?= .
CC ?= gcc
WARN = -Wall -Wextra -Wshadow
SAN ?= -fsanitize=address,undefined -fno-sanitize-recover=undefined
TOOLS = ../../../apps/vrt_49_2/tools
SRC = ../../../apps/vrt_49_2/src
TXS = ../../../lib/esp_sdr/src/txs
INC = -I$(SRC) -I$(TOOLS) -I$(TOOLS)/stub -I$(TXS)
HDRS = $(SRC)/tx_proto.h $(TOOLS)/tx_pace.h $(TOOLS)/tx_board.h $(TOOLS)/tx_src.h $(TOOLS)/tx_check.h
RXHDRS = $(TOOLS)/vrt_unpack.h

.DEFAULT_GOAL := unit

$(OUT)/test_unpack: test_unpack.c $(RXHDRS)
	$(CC) -O1 -g $(WARN) $(SAN) -I$(TOOLS) -o $@ test_unpack.c

$(OUT)/test_tx: test_tx.c $(HDRS) $(TXS)/txs_wire.c $(TXS)/txs_credit.c
	$(CC) -O1 -g $(WARN) $(SAN) -pthread $(INC) \
		-o $@ test_tx.c $(TXS)/txs_wire.c $(TXS)/txs_credit.c -lm

# the tools under test come from the tools Makefile (which decides what is stale), into the same OUT;
# the binaries depend on one phony goal per call, so that the sub-make runs once
tools-tx:
	$(MAKE) -C $(TOOLS) OUT=$(abspath $(OUT)) CC="$(CC)" all

tools-rx:
	$(MAKE) -C $(TOOLS) OUT=$(abspath $(OUT)) CC="$(CC)" rx

unit: $(OUT)/test_unpack $(OUT)/test_tx
	$(OUT)/test_unpack
	$(OUT)/test_tx

test: unit tools-tx
	./loopback_tx.sh $(OUT)/vrt_tx $(OUT)/tx_fake

rx-test: tools-rx
	./loopback_rx.sh $(OUT)/vrt_udp $(OUT)/vrt_fake

clean:
	rm -f $(OUT)/vrt_tx $(OUT)/tx_fake $(OUT)/test_tx $(OUT)/test_unpack $(OUT)/vrt_udp $(OUT)/vrt_fake

.PHONY: tools-tx tools-rx unit test rx-test clean
