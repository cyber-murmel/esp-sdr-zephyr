/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Burst I/Q pipeline across both cores: CPU 0 captures, CPU 1 processes.
 */

#include <math.h>
#include <string.h>

#include <zephyr/app_version.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_place.h>

#include "vrt_rx.h"
#include "vrt_tx.h"
#include "app_cpu.h"
#include "app_usb.h"

LOG_MODULE_REGISTER(stream, LOG_LEVEL_INF);

#define CAPTURE_CPU 0
#define PROCESS_CPU 1
#define CAPTURE_STACK_SIZE 2048
#define PROCESS_STACK_SIZE 3072

/* Bursts live above the capture bank: frees low DRAM for the USB buffers. */
K_MEM_SLAB_DEFINE_IN_SECT(burst_slab, ESP_SDR_DATA_F(STATE, burst_slab, NOINIT),
			  sizeof(struct vrt_rx_burst), CONFIG_APP_RX_BURSTS, 4);
K_MSGQ_DEFINE(burst_q, sizeof(struct vrt_rx_burst *), CONFIG_APP_RX_BURSTS, 4);

K_THREAD_STACK_DEFINE(capture_stack, CAPTURE_STACK_SIZE);
K_THREAD_STACK_DEFINE(process_stack, PROCESS_STACK_SIZE);
static struct k_thread capture_thread, process_thread;

static atomic_t capture_cpu = ATOMIC_INIT(-1), process_cpu = ATOMIC_INIT(-1);
static atomic_t stalls;
/* Decimation factor, 1 = raw bursts at the capture rate. */
static atomic_t rx_decim = ATOMIC_INIT(1);
/* Algorithm used when rx_decim > 1. */
static atomic_t rx_mode = ATOMIC_INIT(VRT_RX_DECIM_CIC);

/* Decimated bursts must fit the burst buffer. */
BUILD_ASSERT(ESP_SDR_SAMPLES_MAX / VRT_RX_DECIM_MIN <= CONFIG_APP_RX_BURST_SAMPLES + 3U);
BUILD_ASSERT(sizeof(struct esp_sdr_iq16) == sizeof(struct esp_sdr_iq16));

int vrt_rx_set_rate(uint32_t freq_hz)
{
	uint32_t sample_rate_hz = esp_sdr_rx_rate_hz(CONFIG_APP_RX_RATE), mask;

	if (freq_hz == 0U || sample_rate_hz % freq_hz != 0U) {
		return -EINVAL;
	}
	mask = sample_rate_hz / freq_hz;
	if (mask != 1U && (mask < VRT_RX_DECIM_MIN || mask > ESP_SDR_RX_DECIM_MAX)) {
		return -EINVAL;
	}
	atomic_set(&rx_decim, (atomic_val_t)mask);
	return 0;
}

uint32_t vrt_rx_get_rate(void)
{
	return esp_sdr_rx_rate_hz(CONFIG_APP_RX_RATE) / (uint32_t)atomic_get(&rx_decim);
}

int vrt_rx_set_decim(enum vrt_rx_decim mode)
{
	if (mode != VRT_RX_DECIM_CIC && mode != VRT_RX_DECIM_FOLD) {
		return -EINVAL;
	}
	atomic_set(&rx_mode, (atomic_val_t)mode);
	return 0;
}

enum vrt_rx_decim vrt_rx_get_decim(void)
{
	return (enum vrt_rx_decim)atomic_get(&rx_mode);
}

static void capture(void *p1, void *p2, void *p3)
{
	enum esp_sdr_rate rate = CONFIG_APP_RX_RATE;
	uint32_t seq = 0;
	int ret;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	ret = esp_sdr_init();
	if (ret == 0) {
		ret = esp_sdr_set_freq(CONFIG_APP_FREQ_MHZ);
	}
	if (ret != 0) {
		LOG_ERR("radio setup failed (%d)", ret);
		return;
	}

	for (;;) {
		struct vrt_rx_burst *burst;

		if (k_mem_slab_alloc(&burst_slab, (void **)&burst, K_NO_WAIT) != 0) {
			/* Process side is behind: wait, which also lets it run on one CPU. */
			atomic_inc(&stalls);
			(void)k_mem_slab_alloc(&burst_slab, (void **)&burst, K_FOREVER);
		}
		uint32_t mask = (uint32_t)atomic_get(&rx_decim);

		if (mask > 1U) {
			/* Whole bank, decimated on the capture core while it still holds the bank. */
			enum vrt_rx_decim mode = (enum vrt_rx_decim)atomic_get(&rx_mode);
			size_t count;
			uint64_t first;

			if (mode == VRT_RX_DECIM_FOLD) {
				ret = esp_sdr_rx_capture_folded(rate, ESP_SDR_SAMPLES_MAX / mask * mask,
								 mask, (struct esp_sdr_iq16 *)burst->iq,
								 ARRAY_SIZE(burst->iq), &count, &first);
				burst->full_scale = 512;
			} else {
				ret = esp_sdr_rx_capture_decimated(rate, ESP_SDR_SAMPLES_MAX / mask * mask,
								    mask, (struct esp_sdr_iq16 *)burst->iq,
								    ARRAY_SIZE(burst->iq), &count, &first);
				burst->full_scale = 32768;
			}
			burst->count = count;
			burst->timestamp_ns = first;
			burst->rate_hz = esp_sdr_rx_rate_hz(rate) / mask;
		} else {
			uint64_t first;

			/* Converted under the radio lock: a TX session reuses the bank. */
			ret = esp_sdr_rx_capture_iq(rate, CONFIG_APP_RX_BURST_SAMPLES,
						    (struct esp_sdr_iq16 *)burst->iq, &first);
			if (ret == 0) {
				burst->count = CONFIG_APP_RX_BURST_SAMPLES;
				/* The engine starts on the trigger: arming time is the first sample. */
				burst->timestamp_ns = first;
				burst->rate_hz = esp_sdr_rx_rate_hz(rate);
				burst->full_scale = 512;
			}
		}
		if (ret != 0) {
			LOG_WRN("capture failed (%d)", ret);
			k_mem_slab_free(&burst_slab, burst);
			k_sleep(K_MSEC(100));
			continue;
		}
		burst->seq = seq++;
		burst->freq_mhz = esp_sdr_get_freq();
		burst->gain = esp_sdr_rx_get_gain();
		atomic_set(&capture_cpu, arch_curr_cpu()->id);
		k_msgq_put(&burst_q, &burst, K_FOREVER);

		if (CONFIG_APP_RX_BURST_INTERVAL_MS > 0) {
			k_sleep(K_MSEC(CONFIG_APP_RX_BURST_INTERVAL_MS));
		}
	}
}


static void process(void *p1, void *p2, void *p3)
{
	uint32_t bursts = 0, samples = 0;
	int64_t window_start = k_uptime_get();
	float power = 0.0f;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		struct vrt_rx_burst *burst;
		uint64_t sum = 0;
		int64_t now;

		k_msgq_get(&burst_q, &burst, K_FOREVER);
		atomic_set(&process_cpu, arch_curr_cpu()->id);

		/* Integer energy: at most 2 * 32768^2 per sample, fits 32 bits unsigned. */
		for (size_t j = 0; j < burst->count; j++) {
			int32_t i = burst->iq[j].i, q = burst->iq[j].q;

			sum += (uint32_t)(i * i) + (uint32_t)(q * q);
		}
		power = (float)sum / (float)burst->count /
			((float)burst->full_scale * (float)burst->full_scale);
		vrt_rx_burst(burst);
		bursts++;
		samples += burst->count;
		k_mem_slab_free(&burst_slab, burst);

		now = k_uptime_get();
		if (now - window_start >= 1000) {
			float secs = (float)(now - window_start) / 1000.0f;

			LOG_DBG("capture cpu %ld, process cpu %ld, %u bursts/s, "
				"%.2f MS/s, %.1f dBFS, stalls %ld",
				atomic_get(&capture_cpu), atomic_get(&process_cpu),
				(unsigned int)((float)bursts / secs),
				(double)((float)samples / secs / 1e6f),
				(double)(10.0f * log10f(MAX(power, 1e-12f))), atomic_get(&stalls));
			vrt_rx_report();
			bursts = 0;
			samples = 0;
			window_start = now;
		}
	}
}

ESP_SDR_CODE(COLD, main)
int main(void)
{
	printk("stream %s\n", APP_VERSION_STRING);
	LOG_INF("cpus %u, %u MHz, %u-sample bursts", arch_num_cpus(), CONFIG_APP_FREQ_MHZ,
		CONFIG_APP_RX_BURST_SAMPLES);

#if defined(CONFIG_SCHED_CPU_MASK) && CONFIG_APP_NET_CPU >= 0
	/*
	 * Before USB starts: its bring-up runs on the system work queue, and
	 * the controller interrupt lands on the CPU that allocates it.
	 */
	if (arch_num_cpus() > 1) {
		app_cpu_pin_system_threads(CONFIG_APP_NET_CPU);
	}
#endif
	if (app_usb_init() != 0) {
		LOG_ERR("usb init failed");
	}
	if (vrt_rx_init() != 0) {
		LOG_ERR("stream init failed");
		return 0;
	}
	if (vrt_tx_init() != 0) {
		LOG_ERR("tx init failed");
	}

	k_thread_create(&capture_thread, capture_stack, K_THREAD_STACK_SIZEOF(capture_stack),
			capture, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_FOREVER);
	k_thread_create(&process_thread, process_stack, K_THREAD_STACK_SIZEOF(process_stack),
			process, NULL, NULL, NULL, K_PRIO_PREEMPT(6), 0, K_FOREVER);
	k_thread_name_set(&capture_thread, "rx_capture");
	k_thread_name_set(&process_thread, "rx_process");
#if defined(CONFIG_SCHED_CPU_MASK)
	if (arch_num_cpus() > 1) {
		k_thread_cpu_pin(&capture_thread, CAPTURE_CPU);
		k_thread_cpu_pin(&process_thread, PROCESS_CPU);
#if CONFIG_APP_NET_CPU >= 0
		/* Again for the threads started since (usbd, UDC). */
		app_cpu_pin_system_threads(CONFIG_APP_NET_CPU);
#endif
	}
#endif
	k_thread_start(&capture_thread);
	k_thread_start(&process_thread);
	return 0;
}
