/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ptp_chain's placement rules (zsdr_place.h): everything the receive interrupt and the burst
 * timer run is in IRAM, off the flash cache. chain_math.c's chain_rx and the tx records are
 * placed by chain_ram.ld.
 */

#define ZSDR_PIN_CODE_chain_hook ZSDR_IRAM
#define ZSDR_PIN_CODE_chain_send ZSDR_IRAM
#define ZSDR_PIN_CODE_chain_harvest ZSDR_IRAM
#define ZSDR_PIN_CODE_chain_slot_done ZSDR_IRAM
#define ZSDR_PIN_CODE_chain_burst ZSDR_IRAM
