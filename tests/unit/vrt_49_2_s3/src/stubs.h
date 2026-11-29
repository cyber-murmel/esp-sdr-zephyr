/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What the stubs of the esp_sdr, rate, socket and transport calls recorded.
 */
#ifndef STUBS_H_
#define STUBS_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/net/socket.h>

#define MAX_REPLIES 4
#define MAX_PKTS    8

struct stub_state {
	/* what the esp_sdr calls return (the radio's state) */
	uint32_t freq_mhz;
	int rx_gain;
	int rx_gain_max;
	int tx_gain;
	int tx_gain_max;
	uint32_t rx_rate_hz;
	bool tx_active;
	int set_freq_ret, rx_gain_ret, rate_ret, tx_gain_ret;
	/* the calls that changed something, one "name(value);" each */
	char log[512];
	/* the datagrams sent, and where to */
	struct {
		uint8_t data[160];
		size_t len;
		struct sockaddr_storage to;
		socklen_t to_len;
	} reply[MAX_REPLIES];
	unsigned int nreply;
	/* the packets handed to transport_send() */
	struct {
		uint8_t data[1600];
		size_t len;
	} pkt[MAX_PKTS];
	unsigned int npkt;
};

extern struct stub_state st;
/* The uptime vrt_rx.c sees, in ms; not cleared by stub_reset(). */
extern int64_t fake_ms;

/* Radio back to its power-on state, records cleared. */
void stub_reset(void);

#endif /* STUBS_H_ */
