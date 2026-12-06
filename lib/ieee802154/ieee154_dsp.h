/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Signal processing of the esp_sdr 802.15.4 driver, portable C so the unit
 * test (tests/unit/ieee154_dsp) runs the same code: the transmit
 * waveform from slot templates at the DAC rate, and the receive mix and
 * decimation of 16 MS/s capture words to the PHY's 4 MS/s.
 */

#ifndef IEEE154_DSP_H_
#define IEEE154_DSP_H_

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#include <esp_sdr/esp_sdr_dsp.h>
#include <esp_sdr/esp_sdr_rx.h>
#include <esp_sdr/esp_sdr_tx.h>
#include <esp_sdr/ieee154_phy.h>

/* The LO sits this far below the channel: its leakage and the DC offset stay out of the band. */
#define IEEE154_DSP_LO_OFFSET_MHZ 4U

/* ------------------------------------------------------------- transmit */

/* DAC rate 40 MS/s: one chip period (0.5 us) is one slot. */
#define IEEE154_DSP_SLOT      20U
#define IEEE154_DSP_CHIPS_MAX ((6U + IEEE154_PHY_PSDU_MAX) * 2U * 32U)

/*
 * Slot s carries the first half of chip s's half-sine pulse and the second
 * half of chip s - 1's, on I for even chips and Q for odd ones (O-QPSK). The
 * offset rotation (period 10 samples at 40 MS/s) restarts every slot, so 2
 * parities x 3 x 3 chip states (none, 0, 1) cover every slot.
 */
typedef uint32_t ieee154_dsp_tmpl_t[2][3][3][IEEE154_DSP_SLOT] __aligned(16);

struct ieee154_dsp_tx {
	uint32_t chips[IEEE154_DSP_CHIPS_MAX / 32U];
	uint32_t nchips;
	const ieee154_dsp_tmpl_t *tmpl;
};

/*
 * A waveform generator: DAC words [index, index + n) of the frame in @p user (a struct
 * ieee154_dsp_tx) into dst, the shape of esp_sdr_ring_gen_t and esp_sdr_tx_dac_gen_t. The type of
 * the driver's hot-swap stage tx_gen (lib/ieee802154/ieee154_esp_sdr.c; its kernels are in
 * tests/bench/wpan/kernels, which share this header: it is the stage's ABI).
 */
typedef void (*ieee154_dsp_tx_gen_fn_t)(void *user, uint32_t *dst, uint64_t index, uint32_t n);

/* Pulse amplitude of a chip state: 0 none, 1 for a 0 chip, 2 for a 1 chip. */
static inline float ieee154_dsp_chip_sign(int chip_state)
{
	return chip_state == 0 ? 0.0f : (chip_state == 2 ? 1.0f : -1.0f);
}

/* The 20 DAC words of one slot kind, see ieee154_dsp_tmpl_init(). */
static inline void ieee154_dsp_tmpl_init_slot(ieee154_dsp_tmpl_t *tmpl, float amp, bool conj,
					      int parity, int cur_chip, int prv_chip)
{
	const float cur = ieee154_dsp_chip_sign(cur_chip);
	const float prv = ieee154_dsp_chip_sign(prv_chip);

	for (unsigned int slot_sample = 0; slot_sample < IEEE154_DSP_SLOT; slot_sample++) {
		float cur_phase = ESP_SDR_TAU_F * (float)slot_sample;
		float prv_phase = ESP_SDR_TAU_F * (float)(slot_sample + 20U);
		float cur_pulse = cur * sinf(cur_phase / 80.0f);
		float prv_pulse = prv * sinf(prv_phase / 80.0f);
		float i = parity == 0 ? cur_pulse : prv_pulse, q = parity == 0 ? prv_pulse : cur_pulse;
		float mix_phase_rad = ESP_SDR_TAU_F * (float)IEEE154_DSP_LO_OFFSET_MHZ / 40.0f *
				      (float)slot_sample;
		float i_rotated = amp * (i * cosf(mix_phase_rad) - q * sinf(mix_phase_rad));
		float q_rotated = amp * (i * sinf(mix_phase_rad) + q * cosf(mix_phase_rad));

		(*tmpl)[parity][cur_chip][prv_chip][slot_sample] = esp_sdr_tx_word(
			(int16_t)lrintf(i_rotated), (int16_t)lrintf(conj ? -q_rotated : q_rotated));
	}
}

/* DAC words of every slot kind at amplitude amp (of 511); conj mirrors the spectrum. */
static inline void ieee154_dsp_tmpl_init(ieee154_dsp_tmpl_t *tmpl, float amp, bool conj)
{
	for (int parity = 0; parity < 2; parity++) {
		for (int cur_chip = 0; cur_chip < 3; cur_chip++) {
			for (int prv_chip = 0; prv_chip < 3; prv_chip++) {
				ieee154_dsp_tmpl_init_slot(tmpl, amp, conj, parity, cur_chip, prv_chip);
			}
		}
	}
}

/* Chips of SHR, PHR and psdu (FCS included), symbols low nibble first. */
static inline void ieee154_dsp_tx_build(struct ieee154_dsp_tx *frame, const uint8_t *psdu,
					uint8_t len)
{
	uint32_t nbytes = 6U + len;

	for (uint32_t byte_index = 0; byte_index < nbytes; byte_index++) {
		uint8_t byte_value = byte_index < 4U ? 0x00U : (byte_index == 4U ? 0xa7U : (byte_index == 5U ? len : psdu[byte_index - 6U]));

		frame->chips[2U * byte_index] = ieee154_phy_chips(byte_value & 0xf);
		frame->chips[2U * byte_index + 1U] = ieee154_phy_chips(byte_value >> 4);
	}
	frame->nchips = nbytes * 64U;
}

/* DAC samples of the built frame, including the last chip's second half. */
static inline uint64_t ieee154_dsp_tx_samples(const struct ieee154_dsp_tx *frame)
{
	return (uint64_t)(frame->nchips + 1U) * IEEE154_DSP_SLOT;
}

/* State of chip n: 0 none, 1 for a 0 chip, 2 for a 1 chip. Inlined: IRAM callers must not call out. */
static inline __attribute__((always_inline)) int ieee154_dsp_chip(const struct ieee154_dsp_tx *frame,
								  uint32_t chip_index)
{
	if (chip_index >= frame->nchips) {
		return 0;
	}
	return 1 + (int)((frame->chips[chip_index / 32U] >> (31U - chip_index % 32U)) & 1U);
}

#if defined(CONFIG_SOC_SERIES_ESP32S3)
/* PS.INTLEVEL: nonzero while interrupts are masked (arch_irq_lock()). */
#define IEEE154_DSP_PS_INTLEVEL 0xfU
/* CPENABLE bit of the vector unit (coprocessor 3). */
#define IEEE154_DSP_CPENABLE_PIE BIT(3)

/*
 * Whether the slot copy may use the vector unit: the caller (the ring, the DAC filler) enabled
 * it on this CPU and holds interrupts off, as nothing saves its registers. Any other caller
 * (a thread, the ACK precompute) takes the scalar copy.
 */
static inline bool ieee154_dsp_vec_ok(void)
{
	uint32_t cpenable, ps_value;

	__asm__ volatile("rsr.cpenable %0" : "=r"(cpenable));
	__asm__ volatile("rsr.ps %0" : "=r"(ps_value));
	return (cpenable & IEEE154_DSP_CPENABLE_PIE) != 0U && (ps_value & IEEE154_DSP_PS_INTLEVEL) != 0U;
}

/* One 80 byte slot, both pointers 16 byte aligned: five 128-bit loads and stores (q0 to q3). */
static inline __attribute__((always_inline)) void ieee154_dsp_copy_slot_vec(uint32_t *dst,
									    const uint32_t *src)
{
	__asm__ volatile("ee.vld.128.ip q0, %[s], 16\n\t"
			 "ee.vld.128.ip q1, %[s], 16\n\t"
			 "ee.vld.128.ip q2, %[s], 16\n\t"
			 "ee.vst.128.ip q0, %[d], 16\n\t"
			 "ee.vld.128.ip q3, %[s], 16\n\t"
			 "ee.vst.128.ip q1, %[d], 16\n\t"
			 "ee.vld.128.ip q0, %[s], 16\n\t"
			 "ee.vst.128.ip q2, %[d], 16\n\t"
			 "ee.vst.128.ip q3, %[d], 16\n\t"
			 "ee.vst.128.ip q0, %[d], 16\n\t"
			 : [s] "+r"(src), [d] "+r"(dst)
			 :
			 : "memory");
}
#else
static inline bool ieee154_dsp_vec_ok(void)
{
	return false;
}

static inline void ieee154_dsp_copy_slot_vec(uint32_t *dst, const uint32_t *src)
{
	ARG_UNUSED(dst);
	ARG_UNUSED(src);
}
#endif

/* One slot as groups of 4: plain word stores, a memcpy call per slot costs more than the copy. */
static inline __attribute__((always_inline)) void ieee154_dsp_copy_slot(uint32_t *dst,
									const uint32_t *src)
{
	for (uint32_t k = 0; k < IEEE154_DSP_SLOT; k += 4U) {
		uint32_t word0 = src[k], word1 = src[k + 1U], word2 = src[k + 2U], word3 = src[k + 3U];

		dst[k] = word0;
		dst[k + 1U] = word1;
		dst[k + 2U] = word2;
		dst[k + 3U] = word3;
	}
}

/*
 * The vector copy where vec says so, else the scalar one. tx_gen is built with
 * no-unswitch-loops, so this branch stays in the slot loop and IRAM holds one loop copy.
 */
static inline __attribute__((always_inline)) void
ieee154_dsp_copy_slot_any(bool vec, uint32_t *dst, const uint32_t *src)
{
	if (vec) {
		ieee154_dsp_copy_slot_vec(dst, src);
	} else {
		ieee154_dsp_copy_slot(dst, src);
	}
}

/*
 * DAC words for samples [index, index + count_samples) of the frame (an esp_sdr_tx_dac_gen_t
 * body). Has to beat the DAC (40 MS/s) with room to spare.
 *
 * Whole slots that have a next chip run off a shift register of the chips: the next slot's
 * template is its parity, the next chip and this chip, added as word offsets (no divide, bounds
 * check or variable shift per slot). The slot goes in five 128-bit copies where the vector unit
 * is on and the addresses are aligned, else as scalar groups of 4. The first and last slot of a
 * chunk and the last slot of the frame (no next chip) are copied word by word. The words are
 * those of the per-slot chip lookup this replaced (tests/unit/ieee154_dsp).
 */
static inline void ieee154_dsp_tx_gen(const struct ieee154_dsp_tx *frame, uint32_t *dst,
				      uint64_t index, uint32_t count_samples)
{
	/* Word strides in the template array: parity, chip, previous chip. */
	enum { PAR = 9 * IEEE154_DSP_SLOT, CUR = 3 * IEEE154_DSP_SLOT, PRV = IEEE154_DSP_SLOT };
	const uint32_t *base = &(*frame->tmpl)[0][0][0][0];
	const uint32_t nchips = frame->nchips;
	uint32_t slot_index = (uint32_t)(index / IEEE154_DSP_SLOT);
	uint32_t offset_samples = (uint32_t)(index % IEEE154_DSP_SLOT);
	const bool vec = ieee154_dsp_vec_ok() && (((uintptr_t)dst | (uintptr_t)base) & 15U) == 0U;

	while (count_samples > 0U) {
		uint32_t run = count_samples / IEEE154_DSP_SLOT;
		/* Chip states: 0 none (past the end), 1, 2. */
		const uint32_t cur = (uint32_t)ieee154_dsp_chip(frame, slot_index);
		const uint32_t prv = slot_index == 0U ? 0U : (uint32_t)ieee154_dsp_chip(frame, slot_index - 1U);

		if (offset_samples != 0U || run == 0U || slot_index + 1U >= nchips) {
			const uint32_t *src = base + (slot_index & 1U) * PAR + cur * CUR + prv * PRV;
			uint32_t cnt = MIN(count_samples, IEEE154_DSP_SLOT - offset_samples);

			for (uint32_t k = 0; k < cnt; k++) {
				dst[k] = src[offset_samples + k];
			}
			dst += cnt;
			count_samples -= cnt;
			offset_samples = 0U;
			slot_index++;
			continue;
		}
		/* Slots slot_index .. slot_index + run - 1, each followed by an existing chip. */
		run = MIN(run, nchips - 1U - slot_index);
		count_samples -= run * IEEE154_DSP_SLOT;

		/* c20 and c60: cur at both strides; p20: prv. */
		uint32_t par = (slot_index & 1U) != 0U ? PAR : 0U;
		uint32_t c20 = cur * PRV;
		uint32_t c60 = cur * CUR;
		uint32_t p20 = prv * PRV;
		uint32_t next_chip = slot_index + 1U;

		slot_index += run;
		while (run > 0U) {
			/* The chips from next_chip on, as many as this word of them holds. */
			uint32_t chip_word = frame->chips[next_chip / 32U] << (next_chip % 32U);
			uint32_t k = MIN(run, 32U - next_chip % 32U);

			run -= k;
			next_chip += k;
			do {
				const uint32_t chip_mask = 0U - (chip_word >> 31);
				const uint32_t n20 = PRV + (PRV & chip_mask), n60 = CUR + (CUR & chip_mask);

				ieee154_dsp_copy_slot_any(vec, dst, base + par + c60 + p20);
				dst += IEEE154_DSP_SLOT;
				chip_word <<= 1;
				/* Parity flips, this chip becomes the previous one. */
				par = PAR - par;
				p20 = c20;
				c20 = n20;
				c60 = n60;
			} while (--k > 0U);
		}
	}
}

/* -------------------------------------------------------------- receive */

#define IEEE154_DSP_DECIM 4U
#define IEEE154_DSP_NTAPS 27U

/* Outputs of ieee154_dsp_mix_decimate() for n input words. */
#define IEEE154_DSP_DECIM_OUT(n) (((n) - IEEE154_DSP_NTAPS) / IEEE154_DSP_DECIM + 1U)

/* Hamming windowed sinc, cutoff 1.6 MHz at 16 MS/s, Q14: -0.8 dB at 1 MHz, -51 dB from 3 MHz. */
static const int16_t ieee154_dsp_taps[IEEE154_DSP_NTAPS] = {
	30, 38, 37, 0, -95, -233, -342, -303, 0, 612, 1457, 2342, 3015, 3266,
	3015, 2342, 1457, 612, 0, -303, -342, -233, -95, 0, 37, 38, 30,
};

/*
 * 16 MS/s receive words to interleaved I/Q at 4 MS/s, +-8192 full scale:
 * output k = sum over t of taps[t] x[4k + t] (-j)^(4k + t). qsign -1
 * conjugates the result. Returns the output count.
 *
 * Every word lies under the taps of about 7 outputs: unpacked tap by tap,
 * each was unpacked 7 times (4 operations each). So a first pass turns each
 * word in place into its mixed I and Q, two int16 (I in the low half), with
 * the mix by -fs/4 as swaps and signs; then the taps, symmetric, take the
 * sum of two mirrored samples a multiply, and the zero taps none. The same
 * products in integers: the result is the tap-by-tap one exactly
 * (tests/unit/ieee154_dsp). Overwrites words.
 */
static inline int16_t *ieee154_dsp_premix(uint32_t *words, size_t count_words)
{
	size_t word_index = 0;

	for (; word_index + 4U <= count_words; word_index += 4U) {
		const int32_t i_word0 = esp_sdr_rx_i(words[word_index]), q_word0 = esp_sdr_rx_q(words[word_index]);
		const int32_t i_word1 = esp_sdr_rx_i(words[word_index + 1U]), q_word1 = esp_sdr_rx_q(words[word_index + 1U]);
		const int32_t i_word2 = esp_sdr_rx_i(words[word_index + 2U]), q_word2 = esp_sdr_rx_q(words[word_index + 2U]);
		const int32_t i_word3 = esp_sdr_rx_i(words[word_index + 3U]), q_word3 = esp_sdr_rx_q(words[word_index + 3U]);

		/* (-j)^n: 1, -j, -1, j. */
		words[word_index] = (uint16_t)i_word0 | ((uint32_t)(uint16_t)q_word0 << 16);
		words[word_index + 1U] = (uint16_t)q_word1 | ((uint32_t)(uint16_t)-i_word1 << 16);
		words[word_index + 2U] = (uint16_t)-i_word2 | ((uint32_t)(uint16_t)-q_word2 << 16);
		words[word_index + 3U] = (uint16_t)-q_word3 | ((uint32_t)(uint16_t)i_word3 << 16);
	}
	for (; word_index < count_words; word_index++) {
		const int32_t i = esp_sdr_rx_i(words[word_index]), q = esp_sdr_rx_q(words[word_index]);
		static const int8_t cos_sign[4] = {1, 0, -1, 0}, sin_sign[4] = {0, 1, 0, -1};
		const int32_t i_mixed = cos_sign[word_index & 3U] * i + sin_sign[word_index & 3U] * q;
		const int32_t q_mixed = cos_sign[word_index & 3U] * q - sin_sign[word_index & 3U] * i;

		words[word_index] = (uint16_t)i_mixed | ((uint32_t)(uint16_t)q_mixed << 16);
	}
	/* The build does not assume strict aliasing (Zephyr's -fno-strict-aliasing). */
	return (int16_t *)words;
}

static inline size_t ieee154_dsp_mix_decimate(uint32_t *words, size_t count_words, int16_t *out,
					      int32_t qsign)
{
	const int16_t *taps = ieee154_dsp_taps;
	const size_t outs = IEEE154_DSP_DECIM_OUT(count_words);
	const int16_t *mixed = ieee154_dsp_premix(words, count_words);

	BUILD_ASSERT(IEEE154_DSP_NTAPS % 2U == 1U, "a middle tap");
	for (size_t k = 0; k < outs; k++) {
		const int16_t *window = &mixed[2U * IEEE154_DSP_DECIM * k];
		const size_t mid = IEEE154_DSP_NTAPS / 2U;
		int32_t acc_i = taps[mid] * window[2U * mid], acc_q = taps[mid] * window[2U * mid + 1U];

		for (size_t tap_index = 0; tap_index < mid; tap_index++) {
			const size_t mirror_index = IEEE154_DSP_NTAPS - 1U - tap_index;

			if (taps[tap_index] != 0) {
				acc_i += taps[tap_index] * (window[2U * tap_index] + window[2U * mirror_index]);
				acc_q += taps[tap_index] * (window[2U * tap_index + 1U] + window[2U * mirror_index + 1U]);
			}
		}
		/* 10-bit input, Q14 taps. */
		out[2 * k] = (int16_t)(acc_i >> 10);
		out[2 * k + 1] = (int16_t)(qsign * (acc_q >> 10));
	}
	return outs;
}

/* ----------------------------------------------------------- measurement */

/*
 * Carrier offset in Hz of an O-QPSK signal in 4 MS/s I/Q (2 samples per
 * chip): x[n] conj(x[n - 2]) turns by +-90 degrees per chip (MSK) plus
 * tau f 0.5 us; its square loses the sign, so the mean square points at
 * 180 degrees + 2 tau f 0.5 us. Uses samples above half the mean power (the
 * signal, when it fills most of the block); unambiguous within +-500 kHz.
 * Sets *power to the mean |x|^2 and *used to the samples counted.
 */
static inline float ieee154_dsp_cfo(const int16_t *samples_iq, size_t count_samples, float *power, size_t *used)
{
	double mean_power = 0.0, mean_i = 0.0, mean_q = 0.0, sum_sq_re = 0.0, sum_sq_im = 0.0;
	size_t cnt = 0, count_strong = 0;

	for (size_t k = 0; k < count_samples; k++) {
		mean_power += (double)samples_iq[2 * k] * samples_iq[2 * k] + (double)samples_iq[2 * k + 1] * samples_iq[2 * k + 1];
	}
	mean_power = count_samples != 0U ? mean_power / (double)count_samples : 0.0;
	/* Carrier feedthrough sits at the channel centre, 0 Hz here: remove the signal's mean. */
	for (size_t k = 0; k < count_samples; k++) {
		double x_i = samples_iq[2 * k], x_q = samples_iq[2 * k + 1];

		if (x_i * x_i + x_q * x_q >= mean_power / 2.0) {
			mean_i += x_i;
			mean_q += x_q;
			count_strong++;
		}
	}
	if (count_strong != 0U) {
		mean_i /= (double)count_strong;
		mean_q /= (double)count_strong;
	}
	for (size_t k = 2; k < count_samples; k++) {
		double x_i = samples_iq[2 * k] - mean_i, x_q = samples_iq[2 * k + 1] - mean_q;
		double y_i = samples_iq[2 * k - 4] - mean_i, y_q = samples_iq[2 * k - 3] - mean_q;

		if ((double)samples_iq[2 * k] * samples_iq[2 * k] + (double)samples_iq[2 * k + 1] * samples_iq[2 * k + 1] < mean_power / 2.0) {
			continue;
		}
		/* z = x conj(y), then z^2 */
		double z_re = x_i * y_i + x_q * y_q, z_im = x_q * y_i - x_i * y_q;

		sum_sq_re += z_re * z_re - z_im * z_im;
		sum_sq_im += 2.0 * z_re * z_im;
		cnt++;
	}
	*power = (float)mean_power;
	*used = cnt;
	if (cnt == 0U) {
		return 0.0f;
	}
	/* arg(-S) = 2 tau f T, T = 0.5 us */
	return (float)(atan2(-sum_sq_im, -sum_sq_re) / (2.0 * ESP_SDR_TAU * 0.5e-6));
}

/*
 * Coarse carrier offset in Hz: the mean instantaneous frequency (phase step
 * per sample at 4 MS/s) of the samples above half the mean power, mean
 * removed. MSK's +-500 kHz deviation averages out over random chips; the
 * estimate is unambiguous within +-1.5 MHz but noisier than
 * ieee154_dsp_cfo().
 */
static inline float ieee154_dsp_freq(const int16_t *samples_iq, size_t count_samples)
{
	double mean_power = 0.0, mean_i = 0.0, mean_q = 0.0, sum = 0.0;
	size_t cnt = 0, count_strong = 0;

	for (size_t k = 0; k < count_samples; k++) {
		mean_power += (double)samples_iq[2 * k] * samples_iq[2 * k] + (double)samples_iq[2 * k + 1] * samples_iq[2 * k + 1];
	}
	mean_power = count_samples != 0U ? mean_power / (double)count_samples : 0.0;
	for (size_t k = 0; k < count_samples; k++) {
		double x_i = samples_iq[2 * k], x_q = samples_iq[2 * k + 1];

		if (x_i * x_i + x_q * x_q >= mean_power / 2.0) {
			mean_i += x_i;
			mean_q += x_q;
			count_strong++;
		}
	}
	if (count_strong != 0U) {
		mean_i /= (double)count_strong;
		mean_q /= (double)count_strong;
	}
	for (size_t k = 1; k < count_samples; k++) {
		double x_i = samples_iq[2 * k] - mean_i, x_q = samples_iq[2 * k + 1] - mean_q;
		double y_i = samples_iq[2 * k - 2] - mean_i, y_q = samples_iq[2 * k - 1] - mean_q;

		if ((double)samples_iq[2 * k] * samples_iq[2 * k] + (double)samples_iq[2 * k + 1] * samples_iq[2 * k + 1] < mean_power / 2.0) {
			continue;
		}
		sum += atan2(x_q * y_i - x_i * y_q, x_i * y_i + x_q * y_q);
		cnt++;
	}
	/* One sample is 0.25 us. */
	return cnt != 0U ? (float)(sum / (double)cnt / (ESP_SDR_TAU * 0.25e-6)) : 0.0f;
}

/*
 * Histogram of the one-chip phase steps arg(x[n] conj(x[n - 2])) of the
 * samples above half the mean power, in 45 degree bins from -180: an
 * O-QPSK (MSK) signal fills the bins around -90 and +90: bins 1 or 2 and
 * 5 or 6, by the sign of the carrier offset.
 */
static inline void ieee154_dsp_steps(const int16_t *samples_iq, size_t count_samples, uint32_t hist[8])
{
	double mean_power = 0.0;

	for (int bin_index = 0; bin_index < 8; bin_index++) {
		hist[bin_index] = 0U;
	}
	for (size_t k = 0; k < count_samples; k++) {
		mean_power += (double)samples_iq[2 * k] * samples_iq[2 * k] + (double)samples_iq[2 * k + 1] * samples_iq[2 * k + 1];
	}
	mean_power = count_samples != 0U ? mean_power / (double)count_samples : 0.0;
	for (size_t k = 2; k < count_samples; k++) {
		double x_i = samples_iq[2 * k], x_q = samples_iq[2 * k + 1];
		double y_i = samples_iq[2 * k - 4], y_q = samples_iq[2 * k - 3];

		if (x_i * x_i + x_q * x_q < mean_power / 2.0) {
			continue;
		}
		double angle_rad = atan2(x_q * y_i - x_i * y_q, x_i * y_i + x_q * y_q);
		int bin_index = (int)((angle_rad + ESP_SDR_TAU / 2.0) / (ESP_SDR_TAU / 8.0));

		hist[bin_index < 0 ? 0 : (bin_index > 7 ? 7 : bin_index)]++;
	}
}

#endif /* IEEE154_DSP_H_ */
