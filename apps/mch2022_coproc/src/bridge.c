/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Who each UART talks to. As in the stock firmware's uart_task.c the ESP32's UART goes to its CDC
 * ACM port or, once the host says so, to its WebUSB interface; the FPGA's likewise, or back to
 * itself for the ESP32's self test. New: the ESP32's UART to interface 6 (COPROC_REQ_LINK_OPEN).
 * Whoever owns a UART also sets its line.
 *
 * One thread moves all the data, woken by the USB functions' completions and the UARTs' DMA, and
 * every millisecond for what the UARTs bring.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "coproc.h"

LOG_MODULE_REGISTER(bridge, LOG_LEVEL_INF);

#define BRIDGE_STACK 1536
#define BRIDGE_PRIO  5
/* A host that reads nothing for this long does not get what it missed on a CDC ACM port. */
#define STALE_MS     200
#define ERRORS_MS    100
/*
 * The bridge thread, the lowest of the firmware's, stops being served when anything hangs: then
 * the badge reboots, and the ESP32 with it, rather than need its power cut.
 */
#define WATCHDOG_MS  2000U
/* The most OUT buffers an interface has (usb_vendor.c). */
#define OUT_BUFFERS_MAX 8
#define LINE_WAIT_MS 10
/* The stock firmware's, for the ESP32's self test. */
#define LOOPBACK_BAUD 1000000U
/* What apps/osmosdr (serial variant) runs at. */
#define LINK_BAUD     2000000U

enum route {
	ROUTE_CDC,
	ROUTE_WEBUSB,
	ROUTE_LINK,
	ROUTE_LOOPBACK,
};

static struct bridge_port {
	enum route route;
	/* The line each owner asked for. */
	struct uart_config cdc_line;
	uint32_t webusb_baud, link_baud;
	/* The line in force. */
	struct uart_config line;
	uint16_t webusb_status;
	/* A buffer from the host, whose it is, how far it went. */
	struct net_buf *out;
	struct vendor_if *out_owner;
	size_t out_off;
	/* The last sign of a host reading its CDC ACM port. */
	int64_t last_read_ms;
} ports[PORT_COUNT];

static K_SEM_DEFINE(wake, 0, 1);
static bool usb_up;
static bool link_open;
static bool loopback;
/* The FPGA's fast line runs; its ready line is up. */
static bool fast_on, fast_ready;
/* Which ring goes out on interface 6 next, whether it stopped between two frames, since when. */
static int merge_port = PORT_ESP32;
static bool merge_between = true;
static int64_t merge_idle_ms;
static uint8_t test_mode;
static uint32_t test_count;

void bridge_wake(void)
{
	k_sem_give(&wake);
}

static enum route route_of(int port)
{
	struct bridge_port *state = &ports[port];

	if (port == PORT_ESP32 && link_open) {
		return ROUTE_LINK;
	}
	if (port == PORT_FPGA && loopback) {
		return ROUTE_LOOPBACK;
	}
	return (state->webusb_status & 1U) != 0U ? ROUTE_WEBUSB : ROUTE_CDC;
}

bool bridge_cdc_owns_esp32(void)
{
	return route_of(PORT_ESP32) == ROUTE_CDC;
}

/* The line the UART's owner wants; 8N1 for all but the CDC ACM port's. */
static void wanted_line(int port, struct uart_config *cfg)
{
	struct bridge_port *state = &ports[port];

	*cfg = state->cdc_line;
	if (route_of(port) != ROUTE_CDC) {
		cfg->parity = UART_CFG_PARITY_NONE;
		cfg->stop_bits = UART_CFG_STOP_BITS_1;
		cfg->data_bits = UART_CFG_DATA_BITS_8;
	}
	/* No such wires. */
	cfg->flow_ctrl = UART_CFG_FLOW_CTRL_NONE;
	switch (route_of(port)) {
	case ROUTE_WEBUSB:
		cfg->baudrate = state->webusb_baud;
		break;
	case ROUTE_LINK:
		cfg->baudrate = state->link_baud;
		break;
	case ROUTE_LOOPBACK:
		cfg->baudrate = LOOPBACK_BAUD;
		break;
	default:
		break;
	}
}

/* Once what is on its way has gone out at the old rate. */
static void line_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	for (int k = 0; k < PORT_COUNT; k++) {
		struct bridge_port *state = &ports[k];
		struct uart_config want;
		int ret;

		wanted_line(k, &want);
		if (memcmp(&want, &state->line, sizeof(want)) == 0) {
			continue;
		}
		for (int waited_ms = 0; waited_ms < LINE_WAIT_MS && !uart_tx_drained(k); waited_ms++) {
			k_msleep(1);
		}
		ret = uart_set_line(k, &want);
		if (ret != 0) {
			/* Mark and space parity, 1.5 stop bits: the line stays. */
			LOG_WRN("UART %d: line refused (%d)", k, ret);
		}
		state->line = want;
		if (k == PORT_ESP32) {
			uint32_t baud_div100 = want.baudrate / 100U;

			regs_set(COPROC_REG_UART0_BAUD, (uint8_t)baud_div100);
			regs_set(COPROC_REG_UART0_BAUD + 1, (uint8_t)(baud_div100 >> 8));
			regs_set(COPROC_REG_UART0_BAUD + 2, (uint8_t)(baud_div100 >> 16));
		}
	}
}
static K_WORK_DEFINE(line_work, line_fn);

static void routes_changed(void)
{
	for (int k = 0; k < PORT_COUNT; k++) {
		ports[k].route = route_of(k);
	}
	(void)k_work_submit(&line_work);
	bridge_wake();
}

void bridge_cdc_line(int port, const struct uart_config *cfg)
{
	ports[port].cdc_line = *cfg;
	(void)k_work_submit(&line_work);
}

void bridge_webusb_status(int port, uint16_t status)
{
	ports[port].webusb_status = status;
	routes_changed();
}

void bridge_webusb_baud(int port, uint32_t baud)
{
	ports[port].webusb_baud = baud;
	(void)k_work_submit(&line_work);
}

void bridge_loopback(bool enable)
{
	loopback = enable;
	routes_changed();
}

void bridge_link_open(bool open)
{
	link_open = open;
	regs_set(COPROC_REG_LINK_STATE, open ? 1U : 0U);
	if (!open && fast_on) {
		(void)bridge_fastlink(0);
	}
	routes_changed();
}

bool bridge_link_is_open(void)
{
	return link_open;
}

int bridge_link_baud(int port, uint32_t baud)
{
	if (port >= PORT_COUNT || baud == 0U) {
		return -EINVAL;
	}
	ports[port].link_baud = baud;
	(void)k_work_submit(&line_work);
	return 0;
}

uint32_t bridge_baud(int port)
{
	return port < PORT_COUNT ? ports[port].line.baudrate : 0U;
}

int bridge_fastlink(uint32_t baud)
{
	int ret = 0;

	if (baud != 0U) {
		ret = fast_rx_start(baud);
	} else {
		fast_rx_stop();
	}
	fast_on = baud != 0U && ret == 0;
	fast_ready = true;
	merge_port = PORT_ESP32;
	merge_between = true;
	bridge_wake();
	return ret;
}

void bridge_set_test(uint8_t mode)
{
	test_mode = mode;
	test_count = 0;
	bridge_wake();
}

uint8_t bridge_get_test(void)
{
	return test_mode;
}

void bridge_usb_up(bool is_up)
{
	usb_up = is_up;
	bridge_wake();
}

/* Throws away what the UART's ring holds in its first contiguous run; how many bytes. */
static size_t uart_rx_discard_run(int port)
{
	const uint8_t *data;
	size_t run_bytes = uart_rx_peek(port, &data);

	uart_rx_consume(port, run_bytes);
	return run_bytes;
}

/* ---- the USB functions ---- */

/* The UART's bytes out on @p vendor's bulk IN, while it has buffers; how many. */
static size_t uart_to_vendor(int port, struct vendor_if *vendor)
{
	size_t room, total = 0;
	struct net_buf *buf;
	/*
	 * What is here now, not until the ring is empty: bytes keep coming as fast as this takes
	 * them, in buffers of a few bytes, and the thread would never get back to its other work.
	 */
	size_t left = uart_rx_pending(port);

	while (left > 0U) {
		const uint8_t *data;
		size_t chunk_bytes = uart_rx_peek(port, &data);

		if (chunk_bytes == 0U) {
			return total;
		}
		buf = vendor_in_get(vendor, &room);
		if (buf == NULL) {
			return total;
		}
		chunk_bytes = MIN(chunk_bytes, room);
		net_buf_add_mem(buf, data, chunk_bytes);
		uart_rx_consume(port, chunk_bytes);
		/* What lies past the ring's end, if the buffer has room for it. */
		if (net_buf_tailroom(buf) > 0U) {
			size_t more = uart_rx_peek(port, &data);

			more = MIN(more, net_buf_tailroom(buf));
			if (more > 0U) {
				net_buf_add_mem(buf, data, more);
				uart_rx_consume(port, more);
			}
		}
		total += buf->len;
		left -= MIN(left, (size_t)buf->len);
		vendor_in_put(vendor, buf, uart_rx_peek(port, &data) > 0U);
	}
	return total;
}

/* @p vendor's bulk OUT into the UART, as the ring takes it (the host waits meanwhile); how many. */
static size_t vendor_to_uart(int port, struct vendor_if *vendor)
{
	struct bridge_port *state = &ports[port];
	size_t total = 0;

	/* As many as can wait at a time: with the host as fast as this, the loop would not end. */
	for (int k = 0; k < OUT_BUFFERS_MAX; k++) {
		size_t written_bytes;

		if (state->out == NULL) {
			state->out = vendor_out_get(vendor);
			state->out_owner = vendor;
			state->out_off = 0;
			if (state->out == NULL) {
				return total;
			}
		}
		written_bytes = uart_tx_write(port, state->out->data + state->out_off, state->out->len - state->out_off);
		state->out_off += written_bytes;
		total += written_bytes;
		if (state->out_off < state->out->len) {
			return total;
		}
		/* A route may have changed since it came: it still goes to the UART. */
		vendor_out_done(state->out_owner, state->out);
		state->out = NULL;
	}
	/* The next ones may be there already. */
	bridge_wake();
	return total;
}

/*
 * Interface 6 with the FPGA's fast line: two rings of whole frames into one pipe. A ring goes on
 * until the other has something and this one has just ended a frame (the zero byte): blocks come
 * from the FPGA, a reply from the ESP32's UART waits for at most one of them.
 */
#define MERGE_WAIT_MS 10

/* Fills @p buf from the two rings, switching at frame ends; how many bytes it added. */
static size_t merge_fill_buffer(struct net_buf *buf, size_t room)
{
	size_t total = 0;

	while (room > 0U) {
		const int other = merge_port == PORT_FAST ? PORT_ESP32 : PORT_FAST;
		const uint8_t *data;
		const bool waiting = uart_rx_pending(other) > 0U;
		size_t chunk_bytes;

		if (merge_between && waiting) {
			merge_port = other;
		}
		/* Not inside MIN(), which reads it twice: the DMA moves on in between. */
		chunk_bytes = uart_rx_peek(merge_port, &data);
		chunk_bytes = MIN(chunk_bytes, room);
		if (chunk_bytes == 0U) {
			/*
			 * Inside a frame that does not go on: a reply on its way, which
			 * comes within this; or a boot message, which has no zero at all.
			 */
			if (waiting && k_uptime_get() - merge_idle_ms > MERGE_WAIT_MS) {
				merge_between = true;
				continue;
			}
			break;
		}
		merge_idle_ms = k_uptime_get();
		if (uart_rx_pending(merge_port == PORT_FAST ? PORT_ESP32 : PORT_FAST) > 0U) {
			const uint8_t *zero = memchr(data, 0, chunk_bytes);

			if (zero != NULL) {
				chunk_bytes = (size_t)(zero - data) + 1U;
			}
		}
		net_buf_add_mem(buf, data, chunk_bytes);
		merge_between = data[chunk_bytes - 1U] == 0U;
		uart_rx_consume(merge_port, chunk_bytes);
		room -= chunk_bytes;
		total += chunk_bytes;
	}
	return total;
}

static size_t merge_to_link(void)
{
	struct vendor_if *vendor = vendor_link;
	size_t total = 0;
	/* What is here now: see uart_to_vendor(). */
	size_t left = uart_rx_pending(PORT_ESP32) + uart_rx_pending(PORT_FAST);

	while (left > 0U) {
		size_t room;
		struct net_buf *buf = vendor_in_get(vendor, &room);

		if (buf == NULL) {
			break;
		}
		total += merge_fill_buffer(buf, room);
		if (buf->len == 0U) {
			net_buf_unref(buf);
			break;
		}
		left -= MIN(left, (size_t)buf->len);
		vendor_in_put(vendor, buf, uart_rx_pending(PORT_ESP32) > 0U ||
					   uart_rx_pending(PORT_FAST) > 0U);
	}
	return total;
}

/* A fuller ring than this holds the FPGA back, until it is down to the other. */
#define FAST_HOLD_ABOVE  24576U
#define FAST_LET_GO_BELOW 12288U

static void fast_flow(void)
{
	const size_t pending = uart_rx_pending(PORT_FAST);

	coproc_stats.fast_peak = MAX(coproc_stats.fast_peak, (uint32_t)pending);
	if (fast_rx_framing_error()) {
		coproc_stats.fast_framing++;
	}
	if (fast_ready && pending > FAST_HOLD_ABOVE) {
		fast_ready = false;
		fast_rx_ready(false);
		coproc_stats.fast_stalls++;
	} else if (!fast_ready && pending < FAST_LET_GO_BELOW) {
		fast_ready = true;
		fast_rx_ready(true);
	}
}

/*
 * Nobody reading a CDC ACM port (it is closed: the host's driver takes nothing then). The next
 * reader gets no old news, as with the stock firmware's small buffers.
 */
static void stale_check(int port, size_t moved)
{
	struct bridge_port *state = &ports[port];
	const uint8_t *data;
	size_t stale_bytes = uart_rx_peek(port, &data);
	int64_t now = k_uptime_get();

	if (moved > 0U || stale_bytes == 0U) {
		state->last_read_ms = now;
	} else if (now - state->last_read_ms > STALE_MS) {
		LOG_WRN("UART %d: %u bytes stale, %d IN buffers out", port, (unsigned int)stale_bytes,
			vendor_in_flight(vendor_cdc[port]));
		while (stale_bytes > 0U) {
			coproc_stats.stale_dropped[port] += stale_bytes;
			uart_rx_consume(port, stale_bytes);
			stale_bytes = uart_rx_peek(port, &data);
		}
		state->last_read_ms = now;
	}
}

static void loopback_service(int port)
{
	const uint8_t *data;
	size_t chunk_bytes = uart_rx_peek(port, &data);
	const size_t room = uart_tx_room(port);
	static uint8_t chunk[128];

	/* What the stock firmware's self test expects back. */
	chunk_bytes = MIN(chunk_bytes, MIN(sizeof(chunk), room));
	for (size_t k = 0; k < chunk_bytes; k++) {
		chunk[k] = data[k] ^ 0xA5U;
	}
	if (chunk_bytes > 0U) {
		uart_rx_consume(port, chunk_bytes);
		(void)uart_tx_write(port, chunk, chunk_bytes);
	}
}

static void drain_out(struct vendor_if *vendor)
{
	struct net_buf *buf;

	for (int k = 0; k < OUT_BUFFERS_MAX && (buf = vendor_out_get(vendor)) != NULL; k++) {
		vendor_out_done(vendor, buf);
	}
}

/* Interface 6 under test: the words count on, across buffers. */
static void test_source(void)
{
	struct vendor_if *vendor = vendor_link;
	struct net_buf *buf;
	size_t room;

	drain_out(vendor);
	while ((buf = vendor_in_get(vendor, &room)) != NULL) {
		size_t words = room / 4U;
		uint8_t *word_out = net_buf_add(buf, words * 4U);

		for (size_t k = 0; k < words; k++, word_out += 4) {
			sys_put_le32(test_count++, word_out);
		}
		coproc_stats.link_in += buf->len;
		vendor_in_put(vendor, buf, true);
	}
}

static void test_loopback(void)
{
	static struct net_buf *out;
	static size_t off;
	struct vendor_if *vendor = vendor_link;

	while (true) {
		struct net_buf *in_buf;
		size_t room, copied_bytes;

		if (out == NULL) {
			out = vendor_out_get(vendor);
			off = 0;
			if (out == NULL) {
				return;
			}
		}
		in_buf = vendor_in_get(vendor, &room);
		if (in_buf == NULL) {
			return;
		}
		copied_bytes = MIN(room, out->len - off);
		net_buf_add_mem(in_buf, out->data + off, copied_bytes);
		off += copied_bytes;
		coproc_stats.link_out += copied_bytes;
		coproc_stats.link_in += copied_bytes;
		vendor_in_put(vendor, in_buf, off < out->len);
		if (off >= out->len) {
			vendor_out_done(vendor, out);
			out = NULL;
		}
	}
}

static void service_port(int port)
{
	struct bridge_port *state = &ports[port];
	struct vendor_if *web = vendor_webusb[port];
	struct vendor_if *cdc = vendor_cdc[port];

	/* As the stock firmware, what comes on a WebUSB interface always goes to its UART. */
	if (state->route != ROUTE_LINK && vendor_enabled(web)) {
		(void)vendor_to_uart(port, web);
	}
	/* What comes on a CDC ACM port that does not own the UART goes nowhere. */
	if (state->route != ROUTE_CDC) {
		drain_out(cdc);
	}
	switch (state->route) {
	case ROUTE_CDC:
		(void)vendor_to_uart(port, cdc);
		stale_check(port, uart_to_vendor(port, cdc));
		break;
	case ROUTE_WEBUSB:
		(void)uart_to_vendor(port, web);
		break;
	case ROUTE_LINK:
		if (test_mode == COPROC_TEST_OFF) {
			coproc_stats.link_out += vendor_to_uart(port, vendor_link);
			if (fast_on) {
				coproc_stats.link_in += merge_to_link();
				fast_flow();
			} else {
				coproc_stats.link_in += uart_to_vendor(port, vendor_link);
			}
		} else {
			/* The UART has no way out meanwhile. */
			(void)uart_rx_discard_run(port);
		}
		break;
	case ROUTE_LOOPBACK:
		loopback_service(port);
		break;
	}
}

static void bridge_fn(void *p1, void *p2, void *p3)
{
	const struct device *const wdt = DEVICE_DT_GET(DT_ALIAS(watchdog0));
	const struct wdt_timeout_cfg wdt_cfg = {
		.window = {.max = WATCHDOG_MS},
		.flags = WDT_FLAG_RESET_SOC,
	};
	int64_t next_errors = 0;
	int wdt_ch = -1;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	if (device_is_ready(wdt)) {
		wdt_ch = wdt_install_timeout(wdt, &wdt_cfg);
		if (wdt_ch >= 0 && wdt_setup(wdt, 0) != 0) {
			wdt_ch = -1;
		}
	}
	for (;;) {
		(void)k_sem_take(&wake, K_MSEC(1));
		if (wdt_ch >= 0) {
			(void)wdt_feed(wdt, wdt_ch);
		}
		if (k_uptime_get() >= next_errors) {
			next_errors = k_uptime_get() + ERRORS_MS;
			for (int k = 0; k < PORT_COUNT; k++) {
				uart_poll_errors(k);
			}
		}
		if (!usb_up) {
			/* Nobody to tell: no old news when somebody comes. */
			for (int k = 0; k < PORT_COUNT; k++) {
				(void)uart_rx_discard_run(k);
			}
			continue;
		}
		if (test_mode == COPROC_TEST_CRASH) {
			k_oops();
		}
		if (test_mode == COPROC_TEST_SOURCE && vendor_enabled(vendor_link)) {
			test_source();
		} else if (test_mode == COPROC_TEST_LOOPBACK && vendor_enabled(vendor_link)) {
			test_loopback();
		}
		for (int k = 0; k < PORT_COUNT; k++) {
			service_port(k);
		}
	}
}

K_THREAD_STACK_DEFINE(bridge_stack, BRIDGE_STACK);
static struct k_thread bridge_thread;

int bridge_start(void)
{
	for (int k = 0; k < PORT_COUNT; k++) {
		struct bridge_port *state = &ports[k];

		state->cdc_line = (struct uart_config){
			.baudrate = 115200,
			.parity = UART_CFG_PARITY_NONE,
			.stop_bits = UART_CFG_STOP_BITS_1,
			.data_bits = UART_CFG_DATA_BITS_8,
			.flow_ctrl = UART_CFG_FLOW_CTRL_NONE,
		};
		state->line = state->cdc_line;
		state->webusb_baud = 115200;
		state->link_baud = LINK_BAUD;
	}
	regs_set(COPROC_REG_UART0_BAUD, (uint8_t)(115200U / 100U));
	regs_set(COPROC_REG_UART0_BAUD + 1, (uint8_t)((115200U / 100U) >> 8));
	k_thread_create(&bridge_thread, bridge_stack, K_THREAD_STACK_SIZEOF(bridge_stack),
			bridge_fn, NULL, NULL, NULL, BRIDGE_PRIO, 0, K_NO_WAIT);
	k_thread_name_set(&bridge_thread, "bridge");
	return 0;
}
