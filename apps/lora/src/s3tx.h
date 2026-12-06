/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The S3 as a LoRa transmitter (CONFIG_APP_LORA_TX): `slora tx ...`, in s3tx.c. What it needs of
 * main.c is declared here too.
 */

#ifndef LORA_S3TX_H_
#define LORA_S3TX_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

/* A frequency in MHz ("2425.5") as kHz; prints the error (main.c). */
int parse_khz(const struct shell *sh, const char *text, uint32_t *khz);

#if IS_ENABLED(CONFIG_APP_LORA_TX)
/* The `slora tx` subcommands. */
extern const union shell_cmd_entry lora_s3tx_cmds;

/* A transmission or the benchmark runs (the live receiver refuses to start meanwhile). */
bool lora_s3tx_busy(void);

/* The radio is up at its first use (main.c). */
int lora_app_radio_up(const struct shell *sh);

/* The receiver's centre and gain after a transmission has moved the LO (main.c). */
int lora_app_radio_restore(const struct shell *sh);

/* The live soft receiver holds the ring (main.c). */
bool lora_app_rx_running(void);
#else
static inline bool lora_s3tx_busy(void)
{
	return false;
}
#endif

#endif /* LORA_S3TX_H_ */
