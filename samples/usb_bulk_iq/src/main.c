/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Receive I/Q with the esp_sdr ring and stream it to the host over a vendor bulk IN endpoint
 * (usb_iq.c). The stream is the raw int16 I/Q pairs, little endian, interleaved
 * (I0 Q0 I1 Q1 ...), full scale 16384, in blocks of USB_IQ_BLOCK bytes; the host reads it with
 * tools/iq_read.py.
 *
 * Three threads, on two CPUs:
 * - ring (CPU 1): esp_sdr_ring_run() masks that CPU's interrupts and calls sink() with decimated
 *   samples; sink() only copies them into a block.
 * - usb (CPU 0): queues the finished blocks on the endpoint, as the host takes them.
 * - main (CPU 0): starts the radio and USB, and prints the rate once a second.
 * The ring runs while the host has the device configured.
 */

#include <errno.h>
#include <stdio.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_place.h>
#include <esp_sdr/esp_sdr_ring.h>
#include <esp_sdr/esp_sdr_rx.h>

#include "app_cpu.h"
#include "sample_usbd.h"
#include "usb_iq.h"

#define BLOCKS CONFIG_USB_IQ_BLOCKS
#define PAIRS  (USB_IQ_BLOCK / (2U * sizeof(int16_t)))

/* The ring takes a power of two as the decimation (Kconfig has the range). */
BUILD_ASSERT(IS_POWER_OF_TWO(CONFIG_USB_IQ_DECIM), "CONFIG_USB_IQ_DECIM must be a power of two");

/* The blocks, in internal RAM (the USB controller reads them by DMA). */
ESP_SDR_BUF_DEFINE(STATE, uint8_t, blocks, [BLOCKS][USB_IQ_BLOCK], 16, NOINIT);
/* 2560: apps/osmosdr measured an 1808 byte peak on this path. */
ESP_SDR_STACK_DEFINE(ring_stack, 2560);
K_THREAD_STACK_DEFINE(usb_stack, 1024);
static struct k_thread ring_thread, usb_thread;

/*
 * Counters that only ever go up, block k being blocks[k % BLOCKS]: the sink fills block
 * "filled", then it is queued on the endpoint ("queued" counts those), then it is done (the
 * host took it). Blocks from done up to filled are owned by USB, the rest by the sink.
 * The counters are never reset, not even when the ring restarts: transfers still in flight
 * would complete against a reset "done" and break the arithmetic above. A restart only drops
 * the partly filled block (fill_pairs); full blocks still waiting are sent or fail as usual.
 */
static atomic_t filled, queued, done, dropped;
static uint32_t fill_pairs;
static K_SEM_DEFINE(usb_wake, 0, 1);
static K_SEM_DEFINE(link_up, 0, 1);

/*
 * Called by the ring with n pairs (interrupts masked, never block). In IRAM: a cache miss here
 * would cost the ring samples.
 */
ESP_SDR_CODE(PACED_CHUNK, sink)
static void sink(void *user, const int16_t *i, const int16_t *q, size_t n, uint64_t index)
{
	ARG_UNUSED(user);
	ARG_UNUSED(index);

	while (n > 0U) {
		uint32_t k = (uint32_t)atomic_get(&filled);
		int16_t *blk = (int16_t *)blocks[k % BLOCKS];
		size_t take = MIN(n, PAIRS - fill_pairs);

		for (size_t p = 0; p < take; p++) {
			blk[2U * (fill_pairs + p)] = i[p];
			blk[2U * (fill_pairs + p) + 1U] = q[p];
		}
		fill_pairs += take;
		i += take;
		q += take;
		n -= take;
		if (fill_pairs < PAIRS) {
			continue;
		}
		fill_pairs = 0;
		if (k - (uint32_t)atomic_get(&done) >= BLOCKS - 1U) {
			/* The host does not keep up: write this block again instead of queueing it. */
			atomic_inc(&dropped);
			continue;
		}
		atomic_inc(&filled);
		k_sem_give(&usb_wake);
	}
}

static void usb_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		(void)k_sem_take(&usb_wake, K_FOREVER);
		while ((uint32_t)atomic_get(&queued) != (uint32_t)atomic_get(&filled)) {
			uint32_t k = (uint32_t)atomic_get(&queued);

			if (usb_iq_submit(blocks[k % BLOCKS], USB_IQ_BLOCK) != 0) {
				/* The host is gone or the queue full: the block counts as sent. */
				atomic_inc(&done);
			}
			atomic_inc(&queued);
		}
	}
}

/* From the USB thread, in the order the blocks were queued. */
void usb_iq_in_done(uint8_t *data, size_t len, int err)
{
	ARG_UNUSED(data);
	ARG_UNUSED(len);
	ARG_UNUSED(err);
	atomic_inc(&done);
}

void usb_iq_link(bool up)
{
	if (up) {
		k_sem_give(&link_up);
	} else {
		/* Ends esp_sdr_ring_run() in the ring thread. */
		esp_sdr_ring_stop();
	}
}

static void ring_fn(void *a, void *b, void *c)
{
	static const struct esp_sdr_ring_cfg cfg = {
		.decim = CONFIG_USB_IQ_DECIM,
		.sink = sink,
	};
	struct esp_sdr_ring_stats st;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		int ret;

		(void)k_sem_take(&link_up, K_FOREVER);
		/* The partly filled block of an earlier stream is dropped; see the counters above. */
		fill_pairs = 0;
		printf("usb_bulk_iq: streaming\n");
		/* Returns 0 after esp_sdr_ring_stop(), -EIO if the ring itself failed. */
		st.status = 0;
		ret = esp_sdr_ring_run(&cfg, &st);
		printf("usb_bulk_iq: stopped (%d), ring status %d\n", ret, (int)st.status);
		if (ret == -EINVAL) {
			/* A configuration error: trying again cannot help. */
			printf("usb_bulk_iq: bad ring configuration, giving up\n");
			return;
		}
		if (ret != 0 && usb_iq_enabled()) {
			/* Do not spin on this CPU: try again in a moment. */
			k_sleep(K_MSEC(10));
			k_sem_give(&link_up);
		}
	}
}

int main(void)
{
	uint32_t rate_hz = ESP_SDR_RING_RATE_HZ / CONFIG_USB_IQ_DECIM;
	uint32_t last_done = 0;
	struct usbd_context *usbd;
	int ret;

	/* Before USB starts: its controller interrupt lands on the CPU that allocates it. */
	app_cpu_pin_system_threads(0);
	usbd = sample_usbd_init_device(NULL);
	if (usbd == NULL || usbd_enable(usbd) != 0) {
		printf("usb_bulk_iq: USB device failed\n");
		return 0;
	}
	ret = esp_sdr_init();
	if (ret == 0) {
		ret = esp_sdr_set_freq(CONFIG_USB_IQ_FREQ_MHZ);
	}
	if (ret == 0) {
		ret = esp_sdr_rx_set_gain(ESP_SDR_RX_GAIN_AUTO);
	}
	if (ret != 0) {
		printf("usb_bulk_iq: radio setup failed: %d\n", ret);
		return 0;
	}
	/* Again for the threads started since (usbd, UDC). */
	k_sleep(K_MSEC(500));
	app_cpu_pin_system_threads(0);

	k_thread_create(&ring_thread, ring_stack, K_KERNEL_STACK_SIZEOF(ring_stack), ring_fn, NULL,
			NULL, NULL, K_PRIO_COOP(2), K_FP_REGS, K_FOREVER);
	k_thread_create(&usb_thread, usb_stack, K_THREAD_STACK_SIZEOF(usb_stack), usb_fn, NULL,
			NULL, NULL, K_PRIO_PREEMPT(3), 0, K_FOREVER);
	k_thread_cpu_pin(&ring_thread, 1);
	k_thread_cpu_pin(&usb_thread, 0);
	k_thread_start(&ring_thread);
	k_thread_start(&usb_thread);
	printf("usb_bulk_iq: ready, %u MHz, %u kS/s\n", esp_sdr_get_freq(), rate_hz / 1000U);

	for (;;) {
		uint32_t now;

		k_sleep(K_SECONDS(1));
		now = (uint32_t)atomic_get(&done);
		if (usb_iq_enabled()) {
			printf("usb_bulk_iq: %u kB/s, %u blocks dropped\n",
			       (now - last_done) * USB_IQ_BLOCK / 1000U,
			       (unsigned int)atomic_get(&dropped));
		}
		last_done = now;
	}
}
