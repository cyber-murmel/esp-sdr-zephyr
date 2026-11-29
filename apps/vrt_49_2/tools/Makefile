# SPDX-License-Identifier: GPL-3.0-or-later
# Host tools of the half duplex VITA 49.2 image: the transmit stream's vrt_tx (sender) and tx_fake (a stand-in
# board on the loopback), and the receive stream's vrt_udp (receiver) and vrt_fake (a stand-in board). Their tests
# (test_tx, test_unpack, the loopback scripts) are in tests/host/vrt_49_2/ (make -C tests/host/vrt_49_2 test).
#   make            build vrt_tx tx_fake
#   make rx         build vrt_udp vrt_fake (they compile libvrt's sources: LIBVRT=<libvrt directory>)
# Plain gcc, no library but libc, libm and pthreads. OUT=dir puts the binaries elsewhere.
OUT ?= .
CC ?= gcc
WARN = -Wall -Wextra -Wshadow
CFLAGS ?= -O2
SRC = ../src
TXS = ../../../lib/esp_sdr/src/txs
INC = -I$(SRC) -I. -Istub -I$(TXS)
HDRS = $(SRC)/tx_proto.h tx_pace.h tx_board.h tx_src.h tx_check.h
RXHDRS = vrt_unpack.h

# libvrt (west.yml), next to esp-sdr-zephyr in the west workspace
LIBVRT ?= ../../../../modules/lib/libvrt
VRTSRC = $(wildcard $(LIBVRT)/src/vrt_*.c) $(LIBVRT)/src/timestamp_to_calendar.c
VRTINC = -I$(LIBVRT)/include -I$(LIBVRT)/src

all: $(OUT)/vrt_tx $(OUT)/tx_fake

rx: $(OUT)/vrt_udp $(OUT)/vrt_fake

$(OUT)/vrt_udp: vrt_udp.c $(RXHDRS)
	$(CC) $(CFLAGS) $(WARN) -pthread $(VRTINC) -o $@ vrt_udp.c $(VRTSRC) -lm

$(OUT)/vrt_fake: vrt_fake.c $(RXHDRS)
	$(CC) $(CFLAGS) $(WARN) -pthread $(VRTINC) -o $@ vrt_fake.c $(VRTSRC) -lm

$(OUT)/vrt_tx: vrt_tx.c $(HDRS)
	$(CC) $(CFLAGS) $(WARN) -pthread $(INC) -o $@ vrt_tx.c -lm

$(OUT)/tx_fake: tx_fake.c $(HDRS) $(TXS)/txs_wire.c
	$(CC) $(CFLAGS) $(WARN) -pthread $(INC) -o $@ tx_fake.c $(TXS)/txs_wire.c -lm

clean:
	rm -f $(OUT)/vrt_tx $(OUT)/tx_fake $(OUT)/vrt_udp $(OUT)/vrt_fake

.PHONY: all rx clean
