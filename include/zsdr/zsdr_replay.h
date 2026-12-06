/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief zsdr loop replay through the modem DAC engine (ESP32-C5, ESP32-S31).
 *
 * The DAC engine plays words out of memory on its own clock: one pass, a
 * number of passes, or endlessly until stopped. The CPU is free meanwhile.
 * Only periodic content fits: the engine owns its memory while it plays, so
 * the CPU can neither refill the buffer nor run the diagnostic-bus ring
 * (zsdr_diag.h, zsdr_diag16.h) or a capture in that time.
 *
 * Write the samples with zsdr_replay_word() into zsdr_replay_buf()
 * before zsdr_replay_start(): the engine drops CPU stores to its block.
 *
 * - ESP32-C5: the dump bank, 80 or 40 MS/s, up to 16383 words. Registers after
 *   upstream ESP-SDR's first C5 transmitter (git show e605684:main/c5_main.c,
 *   emit_dma()).
 * - ESP32-S31: the TCM's group at 0x2F040000 (128 KiB), which the image must
 *   end below (the linker checks), at 80, 40 or 20 MS/s, up to 32768 words.
 *   Captures and the ring give -EBUSY while it plays. Captures land in the
 *   same group (as on the C5, the bank): write the buffer after the last
 *   capture before the start. Measured, as no vendor code programs this
 *   engine: doc/samples/transmit.md.
 */

#ifndef ZSDR_ZSDR_REPLAY_H_
#define ZSDR_ZSDR_REPLAY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zsdr/zsdr.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @addtogroup zsdr_replay
 * @{
 */

#if defined(CONFIG_SOC_SERIES_ESP32S31)
/** Largest number of words in one pass: the engine's group, which its index wraps at. */
#define ZSDR_REPLAY_MAX 32768U
#else
/** Largest number of words in one pass (the engine's 14-bit count). */
#define ZSDR_REPLAY_MAX 16383U
#endif

/** Replay settings. */
struct zsdr_replay_cfg {
	/** ZSDR_RATE_80MSPS or ZSDR_RATE_40MSPS, on the S31 also ZSDR_RATE_20MSPS. */
	enum zsdr_rate rate;
	/** Words per pass, 1 to ZSDR_REPLAY_MAX. */
	size_t count;
	/** Passes: 0 endless (until zsdr_replay_stop()), else 1 to 255. */
	unsigned int passes;
	/**
	 * Transmit power step, 0 to 15, as zsdr_tx_paced_start(). Measured without
	 * effect: the level follows the samples times the scale.
	 */
	unsigned int power;
	/**
	 * DAC digital scale per branch, 1 to 255; 0 takes the default: on the C5 15, as
	 * upstream (the chain compresses above samples times scale of about 1000), on the S31
	 * the scale as it is (255), since its level does not follow the scale monotonically.
	 */
	uint8_t scale;
	/** Bench use: bits ORed into the trigger word. 0 normally. */
	uint32_t ctrl_extra;
};

/** @return DAC word for I and Q, each -511 to 511 (clamped): I in bits 9:0, Q in 19:10. */
static inline uint32_t zsdr_replay_word(int32_t i, int32_t q)
{
	i = i < -511 ? -511 : (i > 511 ? 511 : i);
	q = q < -511 ? -511 : (q > 511 ? 511 : q);
	return zsdr_tx_word((int16_t)i, (int16_t)q);
}

/**
 * @brief The sample buffer the engine plays from.
 *
 * @param words Set to its size in words.
 * @return The buffer; write it only while no replay runs.
 */
uint32_t *zsdr_replay_buf(size_t *words);

/**
 * @brief Turn the transmit chain on and start the engine.
 *
 * Holds the radio (zsdr_lock, a mutex: zsdr_replay_stop() must run on the thread that
 * started) until zsdr_replay_stop(), at the frequency set with
 * zsdr_set_freq().
 *
 * @return 0, -EINVAL for a bad setting, -EAGAIN before zsdr_init() (on the
 *	   S31 also before the first tuning), -EBUSY while a replay runs (on the S31
 *	   also a carrier or a paced stream), -ERANGE for a frequency the chain
 *	   cannot take.
 */
int zsdr_replay_start(const struct zsdr_replay_cfg *cfg);

/**
 * @brief Wait for a finite replay to finish.
 *
 * @param timeout_us Longest wait.
 * @param cycles Set to the CPU cycles from the start to the done flag
 *	   (zsdr_paced_cycles() clock on the C5, the cycle counter on the S31);
 *	   may be NULL.
 * @return 0, -ETIMEDOUT, or -EINVAL for no replay or an endless one.
 */
int zsdr_replay_wait(uint32_t timeout_us, uint32_t *cycles);

/**
 * @brief Start a finished replay again, with the same settings and samples.
 *
 * The output pauses between the done flag and the restart (see
 * doc/samples/transmit.md). Interrupts should be locked around wait and restart.
 *
 * @return 0, or -EINVAL for no replay.
 */
int zsdr_replay_restart(void);

/** @return The trigger register as last read (bench use). */
uint32_t zsdr_replay_ctrl(void);

/** @return Whether a replay holds the radio. */
bool zsdr_replay_active(void);

/** @brief Stop the engine, give the bank back and return to receive. */
void zsdr_replay_stop(void);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* ZSDR_ZSDR_REPLAY_H_ */
