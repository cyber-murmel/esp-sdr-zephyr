/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The (G)FSK modem of the gnuradio.digital stand-ins (esdr_fsk.h); the algorithm and its
 * reasons are in modules/gnuradio/digital/_fsk.py, which this follows line by line.
 */

#include <math.h>
#include <string.h>

#include "esdr_fsk.h"

#define TURN          65536
#define TRIG_BITS     32U
#define TRIG_ERRORS   4U
#define MEAN_SYMBOLS  32
#define FLOOR_START   8
#define FLOOR_SHIFT   12
#define FLOOR_GATE    8
#define TAU_F         6.28318530717958647692f
#define PI_F          (TAU_F / 2.0f)
/* The modulator's cosine: a table over a turn, interpolated (within 0.2 of an LSB). */
#define COS_BITS      10U
#define COS_N         (1U << COS_BITS)

enum { SEARCH, PEND, HEADER, PAYLOAD };

static uint32_t hist_entries(uint32_t sps, uint32_t code_len)
{
	uint32_t size = 1;

	while (size < (code_len + 2U) * sps || size <= (MEAN_SYMBOLS + 1U) * sps) {
		size *= 2U;
	}
	return size;
}

size_t esdr_fsk_rx_size(uint32_t sps, uint32_t code_len)
{
	return sizeof(struct esdr_fsk_rx) + hist_entries(sps, code_len) * sizeof(int32_t);
}

int esdr_fsk_rx_init(struct esdr_fsk_rx *receiver, size_t size, uint32_t sps, uint64_t code,
		     uint32_t code_len, uint32_t threshold, uint32_t max_len)
{
	if (sps < 2U || sps > ESDR_FSK_SPS_MAX || code_len < 8U || code_len > 64U || max_len < 1U ||
	    max_len > ESDR_FSK_LEN_MAX || size < esdr_fsk_rx_size(sps, code_len)) {
		return -1;
	}
	memset(receiver, 0, sizeof(*receiver));
	receiver->sps = sps;
	receiver->code_len = code_len;
	receiver->code = code_len < 64U ? code & ((1ULL << code_len) - 1U) : code;
	receiver->threshold = threshold;
	receiver->max_len = max_len;
	receiver->mask = hist_entries(sps, code_len) - 1U;

	uint32_t trigger_bits = code_len < TRIG_BITS ? code_len : TRIG_BITS;

	receiver->trig_mask = trigger_bits < 32U ? (1U << trigger_bits) - 1U : 0xFFFFFFFFU;
	receiver->trig = (uint32_t)receiver->code & receiver->trig_mask;
	receiver->trig_errors = threshold < TRIG_ERRORS ? threshold : TRIG_ERRORS;
	receiver->csum = 0;
	for (uint32_t i = 0; i < code_len; i++) {
		receiver->csum += ((receiver->code >> (code_len - 1U - i)) & 1U) ? 1 : -1;
	}
	esdr_fsk_rx_reset(receiver);
	return 0;
}

void esdr_fsk_rx_reset(struct esdr_fsk_rx *receiver)
{
	memset(receiver->hist, 0, (receiver->mask + 1U) * sizeof(int32_t));
	memset(receiver->dring, 0, sizeof(receiver->dring));
	memset(receiver->mean, 0, sizeof(receiver->mean));
	memset(receiver->reg, 0, sizeof(receiver->reg));
	receiver->dsum = 0;
	receiver->pi = 0;
	receiver->pq = 0;
	receiver->n = 0;
	receiver->ph = 0;
	receiver->fl = 0;
	receiver->state = SEARCH;
}

uint32_t esdr_fsk_rx_state(const struct esdr_fsk_rx *receiver)
{
	return receiver->state;
}

int32_t esdr_fsk_angle(int32_t real_part, int32_t imag_part)
{
	uint32_t abs_real = real_part >= 0 ? (uint32_t)real_part : -(uint32_t)real_part;
	uint32_t abs_imag = imag_part >= 0 ? (uint32_t)imag_part : -(uint32_t)imag_part;
	uint32_t major = abs_real >= abs_imag ? abs_real : abs_imag,
		 minor = abs_real >= abs_imag ? abs_imag : abs_real;
	int32_t angle;

	if (major == 0U) {
		return 0;
	}
	/* Down to 15 bits, as the Python loop shifts one bit at a time (no clz on every core). */
	while (major >= (1U << 19)) {
		major >>= 4;
		minor >>= 4;
	}
	while (major >= (1U << 15)) {
		major >>= 1;
		minor >>= 1;
	}
	int32_t ratio = (int32_t)((minor << 15) / major);

	angle = (ratio >> 2) + ((((ratio * (32768 - ratio)) >> 15) * 2847) >> 15);
	if (abs_imag > abs_real) {
		angle = 16384 - angle;
	}
	if (real_part < 0) {
		angle = 32768 - angle;
	}
	if (imag_part < 0) {
		angle = -angle;
	}
	return (int32_t)(((uint32_t)(angle + 32768) & 0xFFFFU)) - 32768;
}

static inline int code_bit(const struct esdr_fsk_rx *receiver, uint32_t i)
{
	return (int)((receiver->code >> (receiver->code_len - 1U - i)) & 1U);
}

static inline int32_t hist_at(const struct esdr_fsk_rx *receiver, uint32_t idx)
{
	return receiver->hist[idx & receiver->mask];
}

static int verify(struct esdr_fsk_rx *receiver)
{
	uint32_t sps = receiver->sps, code_len = receiver->code_len;
	int64_t best_corr = 0;
	uint32_t best_e = 0;
	int have = 0;

	for (uint32_t symbol_end = receiver->pend - sps / 2U; symbol_end != receiver->pend + sps;
	     symbol_end++) {
		int64_t corr = 0;

		for (uint32_t i = 0; i < code_len; i++) {
			int32_t level = hist_at(receiver, symbol_end - (code_len - 1U - i) * sps);

			corr += code_bit(receiver, i) ? level : -level;
		}
		if (!have || corr > best_corr) {
			best_corr = corr;
			best_e = symbol_end;
			have = 1;
		}
	}

	uint32_t symbol_end = best_e;
	int64_t corr = best_corr, hist_sum = 0, code_sign_sum = receiver->csum;

	for (uint32_t i = 0; i < code_len; i++) {
		hist_sum += hist_at(receiver, symbol_end - (code_len - 1U - i) * sps);
	}
	int64_t den = (int64_t)code_len * code_len - code_sign_sum * code_sign_sum;
	int64_t num = hist_sum * code_len - corr * code_sign_sum;
	uint32_t errors = 0;

	for (uint32_t i = 0; i < code_len; i++) {
		int64_t level = hist_at(receiver, symbol_end - (code_len - 1U - i) * sps);

		if ((level * den > num) != (code_bit(receiver, i) != 0)) {
			errors++;
		}
	}
	if (errors > receiver->threshold) {
		return 0;
	}
	receiver->num = num;
	receiver->den = den;

	double dc_level = (double)num / (double)den;
	double amp = (double)(corr * code_len - hist_sum * code_sign_sum) / (double)den;
	double var = 0.0;

	for (uint32_t i = 0; i < code_len; i++) {
		double residual =
			(double)hist_at(receiver, symbol_end - (code_len - 1U - i) * sps) -
			dc_level - (code_bit(receiver, i) ? amp : -amp);

		var += residual * residual;
	}
	receiver->cur.errors = errors;
	receiver->cur.phase = symbol_end % sps;
	receiver->cur.dc = dc_level;
	receiver->cur.amp = amp;
	receiver->cur.var = var / (double)code_len;
	receiver->cur.floor = (uint32_t)(receiver->fl >> FLOOR_SHIFT);
	receiver->state = HEADER;
	receiver->bits = 0;
	receiver->acc = 0;
	receiver->power = 0;
	receiver->npower = 0;
	receiver->next = symbol_end + sps;
	return 1;
}

/* The next bit of a frame; true when it completed one (in rx->cur). */
static int take_bit(struct esdr_fsk_rx *receiver, int32_t level, uint32_t sample_index)
{
	receiver->acc =
		(receiver->acc << 1) | ((int64_t)level * receiver->den > receiver->num ? 1U : 0U);
	receiver->bits++;
	if (receiver->state == HEADER) {
		if (receiver->bits == 32U) {
			uint32_t length_first = receiver->acc >> 16,
				 length_second = receiver->acc & 0xFFFFU;

			if (length_first != length_second || length_first == 0U ||
			    length_first > receiver->max_len) {
				receiver->state = SEARCH;
			} else {
				receiver->state = PAYLOAD;
				receiver->want = 8U * length_first;
				receiver->cur.len = length_first;
				receiver->bits = 0;
				receiver->acc = 0;
			}
		}
		return 0;
	}
	if ((receiver->bits & 7U) == 0U) {
		receiver->cur.data[(receiver->bits >> 3) - 1U] = (uint8_t)receiver->acc;
		receiver->acc = 0;
	}
	if (receiver->bits < receiver->want) {
		return 0;
	}
	receiver->state = SEARCH;
	receiver->cur.end = sample_index;
	receiver->cur.power =
		(double)receiver->power / (double)(receiver->npower > 0U ? receiver->npower : 1U);
	return 1;
}

/* The bit due at sample_index, if it is: the frame's end goes to emit. */
static void take_bit_at(struct esdr_fsk_rx *receiver, int32_t filtered, uint32_t sample_index,
			uint32_t sps, esdr_fsk_emit_t emit, void *user)
{
	if (sample_index != receiver->next) {
		return;
	}
	receiver->next += sps;
	if (take_bit(receiver, filtered, sample_index)) {
		emit(user, &receiver->cur);
	}
}

/* The code has been seen in full: check it, and take the bits already behind the sample at
 * sample_index. */
static void confirm_code(struct esdr_fsk_rx *receiver, uint32_t sample_index, uint32_t sps,
			 esdr_fsk_emit_t emit, void *user)
{
	if (!verify(receiver)) {
		receiver->state = SEARCH;
		return;
	}
	/* The first bits after the code may be behind already. */
	while (receiver->state != SEARCH && receiver->next <= sample_index) {
		uint32_t bit_index = receiver->next;

		receiver->next += sps;
		if (take_bit(receiver, hist_at(receiver, bit_index), bit_index)) {
			emit(user, &receiver->cur);
		}
	}
}

void esdr_fsk_rx_process(struct esdr_fsk_rx *receiver, const int16_t *iq_pairs,
			 size_t count_samples, esdr_fsk_emit_t emit, void *user)
{
	uint32_t sps = receiver->sps, mask = receiver->mask;
	int32_t prev_i = receiver->pi, prev_q = receiver->pq;

	for (size_t k = 0; k < count_samples; k++) {
		/* Halved: the products stay within 32 bits. */
		int32_t i = iq_pairs[2U * k] >> 1, q = iq_pairs[2U * k + 1U] >> 1;
		int32_t delta_angle =
			esdr_fsk_angle(i * prev_i + q * prev_q, q * prev_i - i * prev_q);
		uint32_t phase_index = receiver->ph, sample_index = receiver->n;

		prev_i = i;
		prev_q = q;
		receiver->dsum += delta_angle - receiver->dring[phase_index];
		receiver->dring[phase_index] = delta_angle;

		int32_t filtered = receiver->dsum;

		receiver->hist[sample_index & mask] = filtered;
		receiver->mean[phase_index] +=
			filtered - receiver->hist[(sample_index - MEAN_SYMBOLS * sps) & mask];
		receiver->reg[phase_index] =
			(receiver->reg[phase_index] << 1) |
			(filtered * MEAN_SYMBOLS > receiver->mean[phase_index] ? 1U : 0U);

		uint32_t rx_state = receiver->state;

		if (rx_state <= PEND) {
			int64_t power_now = (int64_t)i * i + (int64_t)q * q;

			if (sample_index < (1U << FLOOR_START)) {
				receiver->fl += power_now << (FLOOR_SHIFT - FLOOR_START);
			} else if ((power_now << FLOOR_SHIFT) <= FLOOR_GATE * receiver->fl) {
				receiver->fl += power_now - (receiver->fl >> FLOOR_SHIFT);
			}
		}
		if (rx_state == SEARCH) {
			if (sample_index >= (receiver->code_len + 1U) * sps &&
			    (uint32_t)__builtin_popcount(
				    (receiver->reg[phase_index] ^ receiver->trig) &
				    receiver->trig_mask) <= receiver->trig_errors) {
				receiver->state = PEND;
				receiver->pend = sample_index;
			}
		} else if (rx_state == PEND) {
			if (sample_index == receiver->pend + sps - 1U) {
				confirm_code(receiver, sample_index, sps, emit, user);
			}
		} else {
			receiver->power += (uint64_t)((int64_t)i * i + (int64_t)q * q);
			receiver->npower++;
			take_bit_at(receiver, filtered, sample_index, sps, emit, user);
		}
		receiver->n = sample_index + 1U;
		receiver->ph = phase_index + 1U < sps ? phase_index + 1U : 0U;
	}
	receiver->pi = prev_i;
	receiver->pq = prev_q;
}

/*
 * cos and sin from a table: cosf() and sinf() for every sample took the ESP32-C5 (no FPU) some
 * 0.6 s for a 30-byte packet. The output differs from _fsk.py's by an LSB at most.
 */
/* round(32767 cos(tau k / COS_N)) for a quarter turn and two more (in flash: the S3's DRAM has
 * no room for it). */
static const int16_t cos_tab[COS_N / 4U + 2U] = {
	32767, 32766, 32765, 32761, 32757, 32752, 32745, 32737, 32728, 32717, 32705, 32692,
	32678, 32663, 32646, 32628, 32609, 32589, 32567, 32545, 32521, 32495, 32469, 32441,
	32412, 32382, 32351, 32318, 32285, 32250, 32213, 32176, 32137, 32098, 32057, 32014,
	31971, 31926, 31880, 31833, 31785, 31736, 31685, 31633, 31580, 31526, 31470, 31414,
	31356, 31297, 31237, 31176, 31113, 31050, 30985, 30919, 30852, 30783, 30714, 30643,
	30571, 30498, 30424, 30349, 30273, 30195, 30117, 30037, 29956, 29874, 29791, 29706,
	29621, 29534, 29447, 29358, 29268, 29177, 29085, 28992, 28898, 28803, 28706, 28609,
	28510, 28411, 28310, 28208, 28105, 28001, 27896, 27790, 27683, 27575, 27466, 27356,
	27245, 27133, 27019, 26905, 26790, 26674, 26556, 26438, 26319, 26198, 26077, 25955,
	25832, 25708, 25582, 25456, 25329, 25201, 25072, 24942, 24811, 24680, 24547, 24413,
	24279, 24143, 24007, 23870, 23731, 23592, 23452, 23311, 23170, 23027, 22884, 22739,
	22594, 22448, 22301, 22154, 22005, 21856, 21705, 21554, 21403, 21250, 21096, 20942,
	20787, 20631, 20475, 20317, 20159, 20000, 19841, 19680, 19519, 19357, 19195, 19032,
	18868, 18703, 18537, 18371, 18204, 18037, 17869, 17700, 17530, 17360, 17189, 17018,
	16846, 16673, 16499, 16325, 16151, 15976, 15800, 15623, 15446, 15269, 15090, 14912,
	14732, 14553, 14372, 14191, 14010, 13828, 13645, 13462, 13279, 13094, 12910, 12725,
	12539, 12353, 12167, 11980, 11793, 11605, 11417, 11228, 11039, 10849, 10659, 10469,
	10278, 10087, 9896, 9704, 9512, 9319, 9126, 8933, 8739, 8545, 8351, 8157,
	7962, 7767, 7571, 7375, 7179, 6983, 6786, 6590, 6393, 6195, 5998, 5800,
	5602, 5404, 5205, 5007, 4808, 4609, 4410, 4210, 4011, 3811, 3612, 3412,
	3212, 3012, 2811, 2611, 2410, 2210, 2009, 1809, 1608, 1407, 1206, 1005,
	804, 603, 402, 201, 0, -201,
};

/* cos of p / 2^32 turns, p within a quarter turn (to 2^30 inclusive), Q15. */
static inline int32_t cos_quarter(uint32_t phase)
{
	uint32_t i = phase >> (32U - COS_BITS);
	int32_t fraction = (int32_t)((phase >> (16U - COS_BITS)) & 0xffffU);
	int32_t base = cos_tab[i];

	return base + (((cos_tab[i + 1U] - base) * fraction) >> 16);
}

/* cos of u / 2^32 turns, Q15. */
static inline int32_t cos_turn(uint32_t turns)
{
	uint32_t quarter_phase = turns & 0x3fffffffU, q = (1U << 30) - quarter_phase;

	switch (turns >> 30) {
	case 0:
		return cos_quarter(quarter_phase);
	case 1:
		return -cos_quarter(q);
	case 2:
		return -cos_quarter(quarter_phase);
	default:
		return cos_quarter(q);
	}
}

/* a (counts at full scale, within 2 x 32767) times c (Q15), clipped to +-32767. */
static inline int16_t scale16(int32_t amplitude, int32_t cosine)
{
	int32_t rounded = (amplitude * cosine + (1 << 14)) >> 15;

	return (int16_t)(rounded > 32767 ? 32767 : (rounded < -32767 ? -32767 : rounded));
}

/* The Gaussian filter's output for symbol k at sample j: the taps of every symbol still in it,
 * signed by its bit. */
static inline float shaped_bit_sum(const uint8_t *bits, size_t nbits, size_t k, uint32_t j,
				   uint32_t sps, const float *taps, size_t ntaps)
{
	float filtered = 0.0f;

	for (size_t tap_group = 0; j + tap_group * sps < ntaps; tap_group++) {
		if (tap_group <= k && k - tap_group < nbits) {
			size_t symbol_index = k - tap_group;
			int bit = (bits[symbol_index >> 3] >> (7U - (symbol_index & 7U))) & 1;

			filtered += bit ? taps[j + tap_group * sps] : -taps[j + tap_group * sps];
		}
	}
	return filtered;
}

size_t esdr_fsk_mod(const uint8_t *bits, size_t nbits, uint32_t sps, const float *taps,
		    size_t ntaps, float sensitivity, float amp, int16_t *out, size_t cap,
		    float *phase)
{
	size_t nsym = nbits + (ntaps + sps - 1U) / sps;
	size_t sample_count = nsym * sps;
	float phase_rad = *phase, amp_scaled = amp * 32767.0f;
	int32_t amp_fixed = (int32_t)lroundf(
		amp_scaled > 65534.0f ? 65534.0f
				      : (amp_scaled < -65534.0f ? -65534.0f : amp_scaled));

	if (sps == 0U || sample_count > cap) {
		return 0;
	}
	for (size_t k = 0; k < nsym; k++) {
		for (uint32_t j = 0; j < sps; j++) {
			float filtered = shaped_bit_sum(bits, nbits, k, j, sps, taps, ntaps);

			phase_rad += sensitivity * filtered;
			if (phase_rad > PI_F || phase_rad < -PI_F) {
				phase_rad -= TAU_F * floorf((phase_rad + PI_F) / TAU_F);
			}
			/* ph within a half turn either way: as a turn of 2^32. */
			uint32_t turns = (uint32_t)(int64_t)(phase_rad * (4294967296.0f / TAU_F));

			out[2U * (k * sps + j)] = scale16(amp_fixed, cos_turn(turns));
			out[2U * (k * sps + j) + 1U] =
				scale16(amp_fixed, cos_turn(turns - (1U << 30)));
		}
	}
	*phase = phase_rad;
	return sample_count;
}
