/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Refinement of a narrow burst (refine.h, doc/modem/burst-gating.md "Recursive refinement"): a mixer from
 * a 32-bit phase accumulator and a cascade of half-band decimators in float, block by block: each
 * stage keeps its last inputs as history before a linear block, so that the scratch is the stages'
 * blocks whatever the burst's length and the output may overwrite the input. Each stage is an
 * 11-tap equiripple half-band (Lawson's minimax on its pass band): flat within 0.014 dB up to an
 * eighth of its input rate (a quarter of its output rate), 55 dB down from three eighths, where the
 * images of that band lie. Every output sample is centred on input sample decim k (the stages
 * zero phase, the stream zero beyond its ends), so that sample indices scale exactly. Plain C, no
 * Zephyr: tests/unit/pcap_generic runs it on native_sim.
 */

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <esp_sdr/esp_sdr_dsp.h>

#include "refine.h"

/* Taps of a stage, the centre's index (the delay), the history a stage keeps. */
#define HB_TAPS    11U
#define HB_HALF    ((HB_TAPS - 1U) / 2U)
#define HB_HIST    (HB_TAPS - 1U)
/* Pairs the first stage takes at once. */
#define BLK        64U
/* The taps at 1, 3 and 5 samples from the centre (0.5); the others are zero. */
#define HB_C1      0.301612244f
#define HB_C3      -0.063869865f
#define HB_C5      0.013054642f
/* The noise power a stage passes of white noise: the sum of its squared taps. */
#define HB_NOISE   0.440439f
/* Stages at most: REFINE_DECIM_MAX = 2^STAGES_MAX. */
#define STAGES_MAX 6U
/* A 32-bit binary angle in radians. */
#define NCO_SCALE  (ESP_SDR_TAU_F / 4294967296.0f)

struct hb {
	/* HB_HIST pairs of history (I, Q), then up to BLK new ones. */
	float x[2U * (HB_HIST + BLK)];
	/* New pairs held, the input index of the first of them, the next output's centre (an
	 * input index), outputs still due. */
	uint32_t have, base, next, due;
};

struct rstate {
	struct hb hb[STAGES_MAX];
	unsigned int stages;
	int16_t *out;
	uint32_t k, n;
};

static void *align8(void *pointer)
{
	return (void *)(((uintptr_t)pointer + 7U) & ~(uintptr_t)7U);
}

static inline int16_t sat16(float value)
{
	if (value >= 32767.0f) {
		return INT16_MAX;
	}
	if (value <= -32768.0f) {
		return INT16_MIN;
	}
	return (int16_t)(value >= 0.0f ? value + 0.5f : value - 0.5f);
}

static void put_out(struct rstate *state, float real, float imag)
{
	if (state->k < state->n) {
		state->out[2U * state->k] = sat16(real);
		state->out[2U * state->k + 1U] = sat16(imag);
		state->k++;
	}
}

/*
 * The outputs stage @p stage_index's inputs complete, into the next stage (or the output), then its
 * last HB_HIST inputs kept as history. Output k is centred on input 2 k and needs the inputs up to
 * 2 k + HB_HALF.
 */
static void hb_run(struct rstate *state, unsigned int stage_index)
{
	struct hb *stage = &state->hb[stage_index];
	struct hb *next_stage =
		stage_index + 1U < state->stages ? &state->hb[stage_index + 1U] : NULL;
	float *dst = next_stage != NULL ? &next_stage->x[2U * (HB_HIST + next_stage->have)] : NULL;
	uint32_t next = stage->next, due = stage->due, made = 0U;
	/* Input next's pair in x is next + HB_HIST - base; the window starts HB_HALF before. */
	const uint32_t end = stage->base + stage->have, off = HB_HIST - HB_HALF - stage->base;

	while (due > 0U && next + HB_HALF < end) {
		const float *win = &stage->x[2U * (next + off)];
		float out_re = 0.5f * win[10] + HB_C1 * (win[8] + win[12]) +
			       HB_C3 * (win[4] + win[16]) + HB_C5 * (win[0] + win[20]);
		float out_im = 0.5f * win[11] + HB_C1 * (win[9] + win[13]) +
			       HB_C3 * (win[5] + win[17]) + HB_C5 * (win[1] + win[21]);

		if (dst != NULL) {
			dst[2U * made] = out_re;
			dst[2U * made + 1U] = out_im;
			made++;
		} else {
			put_out(state, out_re, out_im);
		}
		next += 2U;
		due--;
	}
	stage->next = next;
	stage->due = due;
	if (next_stage != NULL) {
		next_stage->have += made;
	}
	memmove(stage->x, &stage->x[2U * stage->have], 2U * HB_HIST * sizeof(stage->x[0]));
	stage->base = end;
	stage->have = 0U;
}

/* Every stage from @p from on runs over what it holds (the first takes at most BLK at once:
 * each later one is given at most half of that and one). */
static void hb_rounds(struct rstate *state, unsigned int from)
{
	for (unsigned int stage_index = from; stage_index < state->stages; stage_index++) {
		hb_run(state, stage_index);
	}
}

unsigned int refine_decim(uint32_t rate_hz, uint32_t bandwidth_hz)
{
	unsigned int decim = 1U;

	if (bandwidth_hz == 0U) {
		return 1U;
	}
	while (decim < REFINE_DECIM_MAX &&
	       (uint64_t)rate_hz >= 4ULL * bandwidth_hz * (2ULL * decim)) {
		decim *= 2U;
	}
	return decim;
}

size_t refine_scratch(uint32_t sample_count)
{
	(void)sample_count;
	return sizeof(struct rstate) + 8U;
}

/*
 * The stages for a decimation by @p decim, each with the outputs it still owes; the noise
 * gain of the cascade comes back.
 */
static float stages_setup(struct rstate *state, uint32_t input_samples, unsigned int decim)
{
	float gain = 1.0f;
	uint32_t outputs_due = input_samples;

	while ((1U << state->stages) < decim) {
		outputs_due /= 2U;
		state->hb[state->stages].due = outputs_due;
		/* White noise through the first stage; the later ones see its flat middle, half
		 * the input's density, and pass HB_NOISE of what lies in their band. */
		gain *= state->stages == 0U ? HB_NOISE : 0.5f;
		state->stages++;
	}
	return gain;
}

/* The phase step per sample, a 32-bit binary angle, of a mix down by @p offset_hz. */
static uint32_t mixer_phase_step(int32_t offset_hz, uint32_t rate_hz)
{
	float turns = (float)offset_hz / (float)rate_hz;
	float scaled;

	/* The phase of sample i is -tau i offset / rate, from 0. */
	turns -= roundf(turns);
	scaled = -turns * 4294967296.0f;
	return (uint32_t)(int64_t)(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
}

/*
 * One block of @p block_len samples from sample @p first on, mixed down and into the first
 * stage (or the output without stages), the stages run over it. The phasor is set at every
 * block and rotated by (@p step_re, @p step_im) between samples.
 */
static inline __attribute__((always_inline)) void
mix_block(struct rstate *state, const struct burst *input, uint32_t first, uint32_t block_len,
	  uint32_t step, float step_re, float step_im)
{
	float phase = (float)(int32_t)(first * step) * NCO_SCALE;
	float phasor_re = cosf(phase), phasor_im = sinf(phase);
	float *stage_in = state->stages > 0U ? &state->hb[0].x[2U * HB_HIST] : NULL;

	for (uint32_t j = 0; j < block_len; j++) {
		float in_re = input->iq[2U * (first + j)], in_im = input->iq[2U * (first + j) + 1U];
		float mixed_re = in_re * phasor_re - in_im * phasor_im;
		float mixed_im = in_re * phasor_im + in_im * phasor_re, rotated_re;

		if (stage_in != NULL) {
			stage_in[2U * j] = mixed_re;
			stage_in[2U * j + 1U] = mixed_im;
		} else {
			put_out(state, mixed_re, mixed_im);
		}
		rotated_re = phasor_re * step_re - phasor_im * step_im;
		phasor_im = phasor_re * step_im + phasor_im * step_re;
		phasor_re = rotated_re;
	}
	if (stage_in != NULL) {
		state->hb[0].have = block_len;
		hb_rounds(state, 0U);
	}
}

/* Each stage's tail: zeros in until it has made its outputs. */
static void stages_flush(struct rstate *state)
{
	for (unsigned int stage_index = 0; stage_index < state->stages; stage_index++) {
		struct hb *stage = &state->hb[stage_index];

		while (stage->due > 0U) {
			memset(&stage->x[2U * (HB_HIST + stage->have)], 0,
			       2U * (BLK - stage->have) * sizeof(stage->x[0]));
			stage->have = BLK;
			hb_rounds(state, stage_index);
		}
	}
}

/* The refined burst @p view of @p input: new rate, centre, indices and levels. */
static void view_fill(struct burst *view, const struct burst *input, int32_t offset_hz,
		      unsigned int decim, const struct rstate *state, int16_t *out, float gain)
{
	*view = *input;
	view->rate_hz = input->rate_hz / decim;
	view->freq_hz = (uint64_t)((int64_t)input->freq_hz + offset_hz);
	view->m0 = input->m0 / decim;
	view->n = state->n;
	view->loud_from = input->loud_from / decim;
	view->loud_to = input->loud_to / decim;
	if (view->n > 0U) {
		if (view->loud_to >= view->n) {
			view->loud_to = view->n - 1U;
		}
		if (view->loud_from > view->loud_to) {
			view->loud_from = view->loud_to;
		}
	}
	view->iq = out;
	/* A narrow signal passes whole, the noise by the stages' noise bandwidth. */
	view->floor = input->floor * gain;
	view->power = (input->power > input->floor ? input->power - input->floor : 0.0f) +
		      input->floor * gain;
}

int refine_run(const struct burst *burst, int32_t offset_hz, unsigned int decim, int16_t *out,
	       void *scratch, size_t scratch_len, struct burst *view)
{
	struct rstate *state;
	struct burst input;
	uint32_t step;
	float gain, step_re, step_im;

	if (burst == NULL || out == NULL || view == NULL || scratch == NULL) {
		return -EINVAL;
	}
	if (decim == 0U || decim > REFINE_DECIM_MAX || (decim & (decim - 1U)) != 0U ||
	    burst->rate_hz == 0U || (burst->n > 0U && burst->iq == NULL)) {
		return -EINVAL;
	}
	if (scratch_len < refine_scratch(burst->n)) {
		return -ENOMEM;
	}
	/* The caller's view may be the burst itself. */
	input = *burst;
	state = align8(scratch);
	memset(state, 0, sizeof(*state));
	state->out = out;
	state->n = input.n / decim;
	gain = stages_setup(state, input.n, decim);

	/* Mixed down by offset_hz. */
	step = mixer_phase_step(offset_hz, input.rate_hz);
	step_re = cosf((float)(int32_t)step * NCO_SCALE);
	step_im = sinf((float)(int32_t)step * NCO_SCALE);
	for (uint32_t first = 0; first < input.n; first += BLK) {
		uint32_t block_len = input.n - first < BLK ? input.n - first : BLK;

		mix_block(state, &input, first, block_len, step, step_re, step_im);
	}
	stages_flush(state);
	view_fill(view, &input, offset_hz, decim, state, out, gain);
	return 0;
}
