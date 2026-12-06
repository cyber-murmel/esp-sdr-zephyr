/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * `slora cal` (cal.c): the crystal correction. What it needs of main.c is declared here too.
 */

#ifndef LORA_CAL_H_
#define LORA_CAL_H_

#include <stdbool.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

/* The `slora cal` subcommands. */
extern const union shell_cmd_entry lora_cal_cmds;

/* esp_sdr_init() has run (the radio comes up on first use, main.c). */
bool lora_app_radio_started(void);

#if IS_ENABLED(CONFIG_APP_LORA_RX)
/* A frame with a good CRC was decoded, carrier offset in Hz (PHY thread). */
void lora_cal_feed(float cfo_hz);

/* The live receiver runs, its LO in kHz, and stop it (main.c). */
bool lora_app_rx_running(void);
uint32_t lora_app_lo_khz(void);
int lora_app_rx_stop(const struct shell *sh);
#endif

#endif /* LORA_CAL_H_ */
