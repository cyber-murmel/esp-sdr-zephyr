/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Stubs for what apps/vrt_49_2/src/s3/vrt_tx.c and vrt_rx.c call: esp_sdr, the receive rate
 * (main.c), the socket and the transport. They record every call that changes something.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_tx.h>

#include "stubs.h"
#include "transport.h"
#include "vrt_rx.h"

LOG_MODULE_REGISTER(stream, LOG_LEVEL_INF);

struct stub_state st;
int64_t fake_ms;

static void note(const char *fmt, ...)
{
	size_t n = strlen(st.log);
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(st.log + n, sizeof(st.log) - n, fmt, ap);
	va_end(ap);
}

void stub_reset(void)
{
	memset(&st, 0, sizeof(st));
	st.freq_mhz = 2412;
	st.rx_gain = ESP_SDR_RX_GAIN_AUTO;
	st.rx_gain_max = 10;
	st.tx_gain = 0;
	st.tx_gain_max = 8;
	st.rx_rate_hz = 16000000U;
}

uint32_t esp_sdr_get_freq(void)
{
	return st.freq_mhz;
}

int esp_sdr_set_freq(uint32_t mhz)
{
	note("set_freq(%u);", mhz);
	if (st.set_freq_ret == 0) {
		st.freq_mhz = mhz;
	}
	return st.set_freq_ret;
}

int esp_sdr_rx_get_gain(void)
{
	return st.rx_gain;
}

int esp_sdr_rx_set_gain(int index)
{
	note("rx_set_gain(%d);", index);
	if (st.rx_gain_ret == 0) {
		st.rx_gain = index;
	}
	return st.rx_gain_ret;
}

int esp_sdr_rx_gain_max(void)
{
	return st.rx_gain_max;
}

uint32_t esp_sdr_rx_rate_hz(enum esp_sdr_rate rate)
{
	return rate == ESP_SDR_RATE_16MSPS ? 16000000U : 0U;
}

int esp_sdr_tx_get_gain(void)
{
	return st.tx_gain;
}

int esp_sdr_tx_set_gain(int index)
{
	note("tx_set_gain(%d);", index);
	if (st.tx_gain_ret == 0) {
		st.tx_gain = index;
	}
	return st.tx_gain_ret;
}

int esp_sdr_tx_gain_max(void)
{
	return st.tx_gain_max;
}

bool esp_sdr_tx_active(void)
{
	return st.tx_active;
}

int esp_sdr_tx_start(uint64_t freq_hz, uint32_t rate_hz)
{
	note("tx_start(%llu,%u);", (unsigned long long)freq_hz, rate_hz);
	st.tx_active = true;
	return 0;
}

int esp_sdr_tx_stop(void)
{
	note("tx_stop();");
	st.tx_active = false;
	return 0;
}

int esp_sdr_tx_write(const struct esp_sdr_iq16 *samples, size_t count)
{
	ARG_UNUSED(samples);
	note("tx_write(%zu);", count);
	return 0;
}

/* The capture side (main.c) owns the receive rate. */
int vrt_rx_set_rate(uint32_t hz)
{
	note("rx_set_rate(%u);", hz);
	if (st.rate_ret == 0) {
		st.rx_rate_hz = hz;
	}
	return st.rate_ret;
}

uint32_t vrt_rx_get_rate(void)
{
	return st.rx_rate_hz;
}

ssize_t z_impl_zsock_sendto(int sock, const void *buf, size_t len, int flags,
			    const struct sockaddr *to, socklen_t to_len)
{
	ARG_UNUSED(sock);
	ARG_UNUSED(flags);
	if (st.nreply >= MAX_REPLIES || len > sizeof(st.reply[0].data) ||
	    to_len > sizeof(st.reply[0].to)) {
		return -1;
	}
	memcpy(st.reply[st.nreply].data, buf, len);
	st.reply[st.nreply].len = len;
	memcpy(&st.reply[st.nreply].to, to, to_len);
	st.reply[st.nreply].to_len = to_len;
	st.nreply++;
	return (ssize_t)len;
}

int transport_init(void)
{
	return 0;
}

int transport_send(const void *buf, size_t len)
{
	if (st.npkt >= MAX_PKTS || len > sizeof(st.pkt[0].data)) {
		return -1;
	}
	memcpy(st.pkt[st.npkt].data, buf, len);
	st.pkt[st.npkt].len = len;
	st.npkt++;
	return 0;
}

void transport_report(void)
{
}

/* Never reached by the tests: vrt_tx_init() and tx_loop() only link. */
int z_impl_zsock_socket(int family, int type, int proto)
{
	ARG_UNUSED(family);
	ARG_UNUSED(type);
	ARG_UNUSED(proto);
	return -1;
}

int z_impl_zsock_bind(int sock, const struct sockaddr *addr, socklen_t len)
{
	ARG_UNUSED(sock);
	ARG_UNUSED(addr);
	ARG_UNUSED(len);
	return -1;
}

int z_impl_zsock_setsockopt(int sock, int level, int optname, const void *optval, socklen_t optlen)
{
	ARG_UNUSED(sock);
	ARG_UNUSED(level);
	ARG_UNUSED(optname);
	ARG_UNUSED(optval);
	ARG_UNUSED(optlen);
	return -1;
}

ssize_t z_impl_zsock_recvfrom(int sock, void *buf, size_t max_len, int flags,
			      struct sockaddr *from, socklen_t *from_len)
{
	ARG_UNUSED(sock);
	ARG_UNUSED(buf);
	ARG_UNUSED(max_len);
	ARG_UNUSED(flags);
	ARG_UNUSED(from);
	ARG_UNUSED(from_len);
	return -1;
}

/* The kernel's uptime, as k_uptime_get() reads it (linked with --wrap): the test's own clock. */
int64_t __wrap_z_impl_k_uptime_ticks(void)
{
	return k_ms_to_ticks_floor64(fake_ms);
}
