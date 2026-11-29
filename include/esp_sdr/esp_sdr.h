/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/**
 * @file
 * @brief ESP-SDR: raw I/Q receive and transmit on the ESP32-S3 Wi-Fi radio.
 *
 * Zephyr port of ESPARGOS esp-sdr, extended with transmit. Both directions
 * share the radio, its LO and the dump engine's SRAM banks: one user at a
 * time, all calls may sleep. Receive: esp_sdr_rx.h; transmit: esp_sdr_tx.h
 * (both included here).
 */

#ifndef ESP_SDR_ESP_SDR_H_
#define ESP_SDR_ESP_SDR_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @addtogroup esp_sdr_radio
 * @{
 */

/**
 * Software tuning limits in MHz. The PLL locks over a much narrower range
 * that differs between chips; esp_sdr_set_freq() reports frequencies outside
 * it with -ERANGE. Below 2210 MHz the LO goes through the 5/6 divider. Measured
 * on one ESP32-S3: 1817 to 2793 MHz on air, 1828 to 2781 MHz without -ERANGE;
 * on one ESP32-C6: 1774 MHz to at least 2856 MHz on air, 1784 to 2884 MHz
 * without -ERANGE.
 */
#define ESP_SDR_FREQ_MIN_MHZ 100U
#define ESP_SDR_FREQ_MAX_MHZ 6000U

/** Limits of one capture or playback burst in complex samples (one dump bank). */
#define ESP_SDR_SAMPLES_MIN 256U
#define ESP_SDR_SAMPLES_MAX 16380U

/**
 * CPU clock in Hz (CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ): the unit of esp_sdr_paced_cycles(), and
 * the clock the CPU-paced rates must divide.
 */
#define ESP_SDR_CPU_HZ (CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 1000000U)

/** Dump banks available for capture and loop playback (CONFIG_ESP_SDR_BANK1 adds one). */
#if defined(CONFIG_ESP_SDR_BANK1)
#define ESP_SDR_BANKS 2
#else
#define ESP_SDR_BANKS 1
#endif

/**
 * Place a static buffer in the internal SRAM above the capture bank (on the
 * ESP32-S3 about 38 KiB, DMA capable). It is not zeroed at boot: buffers only.
 * A multiapp extension defines it beforehand: it has no fixed addresses.
 */
#ifndef ESP_SDR_HIGH_RAM
#define ESP_SDR_HIGH_RAM __attribute__((section(".esp_sdr_high")))
#endif

/**
 * `static type name dims __aligned(align) ESP_SDR_HIGH_RAM`: an app's buffer
 * that must be internal RAM (DMA, ring threads). A multiapp extension gets it
 * from the host's area instead.
 */
#ifndef ESP_SDR_HIGH_BUF_DEFINE
#define ESP_SDR_HIGH_BUF_DEFINE(type, name, dims, align)                                          \
	static type name dims __aligned(align) ESP_SDR_HIGH_RAM
#endif

/**
 * `static type name dims __aligned(align)` in PSRAM. An extension's bss may be in internal RAM,
 * so that an image loading the library as one defines it elsewhere (apps/multiapp).
 */
#ifndef ESP_SDR_PSRAM_BUF_DEFINE
#define ESP_SDR_PSRAM_BUF_DEFINE(type, name, dims, align)                                         \
	static type name dims __aligned(align) EXT_RAM_BSS_ATTR
#endif

/** A kernel thread stack of an app in the high region, as ESP_SDR_HIGH_BUF_DEFINE(). */
#ifndef ESP_SDR_HIGH_STACK_DEFINE
#define ESP_SDR_HIGH_STACK_DEFINE(name, size)                                                     \
	static Z_KERNEL_STACK_DEFINE_IN(name, size, ESP_SDR_HIGH_RAM)
#endif

/**
 * Native dump engine rates; values are the upstream protocol rate indices.
 * The S3 and the ESP32 receive at 80, 40 and 16 MS/s (esp_sdr_rx_rate_hz()), the C5 and
 * the S31 at 80, 40, 20, 10, 8 and 4 MS/s, the C6 at 80 MS/s only (the others return 0); the
 * DAC runs at 80 and 40 MS/s (esp_sdr_tx_rate_hz(), S3 only).
 */
enum esp_sdr_rate {
	ESP_SDR_RATE_80MSPS = 0,
	ESP_SDR_RATE_40MSPS = 1,
	ESP_SDR_RATE_20MSPS = 2,
	ESP_SDR_RATE_10MSPS = 3,
	ESP_SDR_RATE_8MSPS = 4,
	ESP_SDR_RATE_4MSPS = 5,
	ESP_SDR_RATE_16MSPS = 6,
};

/** Complex sample, I then Q, full scale +-32767. */
struct esp_sdr_iq16 {
	int16_t i;
	int16_t q;
};

/**
 * @brief Bring the radio up and tune it to the default frequency.
 *
 * Needs the Wi-Fi driver started; safe to call more than once. The radio
 * rests in the receive state between transmissions.
 *
 * @retval 0 on success.
 * @retval -ENODEV if the Wi-Fi driver is not ready.
 * @retval -EIO if a Wi-Fi call failed.
 */
int esp_sdr_init(void);

/**
 * @brief Give the radio back so that the library can unload (apps/multiapp).
 *
 * Stops a ring run and a burst, ends the DAC's threads, releases the arbiter's claim (the PHY goes
 * down unless Wi-Fi holds it) and takes the library's hooks out of the arbiter. The library is not
 * usable afterwards: esp_sdr_init() runs again with a fresh copy. The caller has stopped the app that
 * calls the library, so nothing is inside it.
 *
 * @retval 0 on success.
 * @retval -EBUSY if a ring run or the DAC did not stop in time; the library stays as it was.
 */
int esp_sdr_release_radio(void);

/**
 * @brief Tune the LO, shared by receive and transmit.
 *
 * Below 2210 MHz the PLL runs at 6/5 of @p mhz behind the 5/6 LO divider (not on the
 * ESP32-C5 and S31, which have none).
 * After tuning, the PLL calibration's VCO window check decides the return
 * value (on the ESP32-C5, a table of measured lock windows: 2150 to 2716 and
 * 4734 to 5900 MHz including the offset). It errs on the safe side: on the chips measured, the PLL still
 * locked about 12 MHz beyond either end of the window.
 *
 * @param mhz Frequency in MHz, ESP_SDR_FREQ_MIN_MHZ to ESP_SDR_FREQ_MAX_MHZ.
 * @retval 0 on success.
 * @retval -EINVAL if out of range.
 * @retval -ERANGE if the VCO ended outside its tuning window: tuned, but the
 *         PLL may not lock there.
 * @retval -EAGAIN if esp_sdr_init() has not run.
 */
int esp_sdr_set_freq(uint32_t mhz);

/**
 * @return Whether the tuning calls check the LO's lock window on this chip (and return -ERANGE
 *         outside it): the VCO status, or on the ESP32-C5 a table of measured windows; false on
 *         the classic ESP32, whose PLL status is not mapped: there they return 0 wherever the
 *         PLL ends up.
 */
bool esp_sdr_freq_window_checked(void);

/** @return Current LO frequency in MHz. */
uint32_t esp_sdr_get_freq(void);

/**
 * @return The LO's offset in kHz (esp_sdr_set_freq_offset()), which esp_sdr_set_freq() keeps: a
 *         caller that tunes to a new MHz with the same offset needs no second retune.
 */
int32_t esp_sdr_get_freq_offset(void);

/**
 * @brief Set an offset in kHz from the whole MHz (esp_sdr_set_freq()) and retune.
 *
 * An offset at the RF: below 2210 MHz, where the LO is the PLL through a 5/6 divider, the PLL
 * moves 6/5 of it, to the nearest kHz together with the crystal correction
 * (esp_sdr_get_lo_residual_hz() tells the rest). A non-zero offset forces direct PLL tuning,
 * also on Wi-Fi channel frequencies.
 *
 * @retval 0 on success.
 * @retval -ERANGE as for esp_sdr_set_freq().
 * @retval -EAGAIN if esp_sdr_init() has not run.
 */
int esp_sdr_set_freq_offset(int32_t khz);

/**
 * @brief Set the whole MHz and the offset in kHz together, with one retune.
 *
 * Only the final LO (@p mhz plus @p khz) is checked against the lock window, not the state in
 * between that esp_sdr_set_freq() followed by esp_sdr_set_freq_offset() passes through (the old
 * offset at the new MHz can be outside the window while the final LO is inside). Callers that
 * move MHz and offset together should use this. Both values stay stored on -ERANGE, as for the
 * single setters.
 *
 * @param mhz Frequency in MHz, ESP_SDR_FREQ_MIN_MHZ to ESP_SDR_FREQ_MAX_MHZ.
 * @param khz Offset in kHz from @p mhz, as for esp_sdr_set_freq_offset().
 * @retval 0 on success.
 * @retval -EINVAL if @p mhz is out of range (nothing changed).
 * @retval -ERANGE as for esp_sdr_set_freq().
 * @retval -EAGAIN if esp_sdr_init() has not run.
 */
int esp_sdr_set_lo(uint32_t mhz, int32_t khz);

/** Largest crystal correction esp_sdr_set_freq_corr_ppb() takes, 50 ppm. */
#define ESP_SDR_FREQ_CORR_MAX_PPB 50000

/**
 * @brief Correct every tuning for the crystal's error and retune.
 *
 * The LO and the sample clock come from one crystal; the correction scales
 * what the PLL is asked for by 1 / (1 + ppb * 1e-9), in the whole kHz the
 * vendor calls take (some 0.2 to 0.4 ppm of rounding left at 2.4 GHz). A
 * correction other than 0 forces direct PLL tuning. esp_sdr_reset_settings()
 * keeps it. With CONFIG_ESP_SDR_CALSTORE, esp_sdr_init() loads the stored one.
 * A constant: it drops a temperature model (esp_sdr_set_freq_corr_model()).
 *
 * @param ppb The crystal's error in ppb, positive when the LO runs high, as
 *        esp_sdr_lte_calibrate() measures it.
 * @retval 0 on success, also before esp_sdr_init() (applied by it).
 * @retval -EINVAL beyond ESP_SDR_FREQ_CORR_MAX_PPB.
 * @retval -ERANGE as for esp_sdr_set_freq().
 */
int esp_sdr_set_freq_corr_ppb(int32_t ppb);

/** @return The crystal correction in force in ppb (the model's at the last retune, if any). */
int32_t esp_sdr_get_freq_corr_ppb(void);

/**
 * @brief How far from the frequency asked for the correction leaves the LO.
 *
 * The vendor tuning calls take whole kHz at the PLL (the classic ESP32's ROM 1/1024 MHz after
 * that), so a correction lands up to 500 Hz there (417 Hz at the RF below 2210 MHz, through the
 * 5/6 divider) from where it should, even when it is right. This is that remainder for the
 * current tuning, by the correction in force: an app can shift its samples by it, or report
 * the centre it gives.
 *
 * @return The LO's offset from the frequency asked for, in Hz at the RF, positive when above.
 */
int32_t esp_sdr_get_lo_residual_hz(void);

/**
 * @brief Read the chip's die temperature (devicetree alias die-temp0).
 *
 * A reading is kept for a second, so frequent callers (every retune) cost nothing.
 *
 * @param dc Set to the temperature in 0.1 degC.
 * @retval 0 on success.
 * @retval -ENOTSUP without CONFIG_ESP_SDR_TEMP.
 * @retval -ENODEV if the sensor is not ready.
 * @retval other negative errno from the sensor.
 */
int esp_sdr_get_temp_dc(int16_t *dc);

/**
 * @brief Set the channel bandwidth flag of the vendor tuning call (experimental).
 *
 * Passed as the bandwidth argument of the PHY's channel setup; 0 (default)
 * is the 20 MHz configuration the receiver was characterized with.
 *
 * @retval 0 on success.
 * @retval -EINVAL above 2.
 * @retval -EAGAIN if esp_sdr_init() has not run.
 */
int esp_sdr_set_channel_bw(unsigned int cbw);

/**
 * @brief Return the radio's settings to those esp_sdr_init() left.
 *
 * The LO at the calibration channel (2412 MHz) without an offset, the 20 MHz
 * channel bandwidth flag, the hardware AGC, the automatic analog low-pass and
 * the default turnaround, for the next user to start from (an app that ends).
 * Nothing that streams is stopped: stop it first.
 *
 * @retval 0 on success.
 * @retval -EAGAIN if esp_sdr_init() has not run.
 * @retval -ERANGE as for esp_sdr_set_freq().
 */
int esp_sdr_reset_settings(void);

/** Radio housekeeping counters, for diagnosis. */
struct esp_sdr_stats {
	/**
	 * Transmit sessions (a stream, a loop playback, or one one-shot burst call such as
	 * esp_sdr_tx_play_for() or esp_sdr_tx_sweep()); forced RX gain re-applied at captures,
	 * and the last one's time.
	 */
	uint32_t dac_sessions, gain_refreshed, gain_apply_us;
};

/** Copy the radio housekeeping counters into @p stats. */
void esp_sdr_get_stats(struct esp_sdr_stats *stats);

/**
 * @brief Read or write a register of the analog baseband (I2C block 0x67), for characterization.
 *
 * Unchecked: wrong values can detune or disable the radio until the next
 * retune or reset.
 */
int esp_sdr_bbtop_read(unsigned int reg);
void esp_sdr_bbtop_write(unsigned int reg, unsigned int val);

/**
 * @brief Set the front end turnaround between transmit and receive.
 *
 * Every switch to TX (playback, loop sessions) and back to RX waits
 * @p settle_us, and with @p retune also reprograms the LO first. Defaults:
 * 3000 us with retune, as after a frequency change (which always retunes and
 * waits the full 3000 us). Shorter turnarounds suit packet links; check the
 * signal quality at the chosen setting.
 *
 * @retval 0 on success.
 * @retval -EINVAL for more than 3000 us.
 */
int esp_sdr_set_turnaround(uint32_t settle_us, bool retune);

/** @} */

#ifdef __cplusplus
}
#endif

#include <esp_sdr/esp_sdr_rx.h>
#include <esp_sdr/esp_sdr_tx.h>

#if defined(CONFIG_SOC_SERIES_ESP32S3) || defined(CONFIG_SOC_SERIES_ESP32S31) || defined(__DOXYGEN__)
/**
 * @brief Keep the SDR off SRAM bank 2 (the capture bank) for the rest of the boot.
 *
 * For an app that uses the bank for something else (apps/multiapp: module code and data). Call
 * before esp_sdr_init(). On the ESP32-S31 the bank is TCM group 3, which the host lends as a heap;
 * the diagnostic-bus ring (esp_sdr_diag16.c) keeps working, every capture, replay, dump ring and
 * transmit through the bank gives -EBUSY. Then:
 * - esp_sdr_rx_capture() and the other captures into the bank, transmit through it and the
 *   triggered and replay paths fail (esp_sdr_bank_usage() refuses them);
 * - esp_sdr_ring_run() runs on banks 0 and 1 only, as with esp_sdr_ring_cfg::spare_bank_app
 *   (a unit of 0 pairs becomes 2048; -EINVAL if the unit is too long for two banks), whatever the
 *   configuration asks;
 * - esp_sdr_ring_burst_buf() gives no buffer, and esp_sdr_stage_init() must not be used.
 */
void esp_sdr_bank2_reserve(void);
#endif

#endif /* ESP_SDR_ESP_SDR_H_ */
