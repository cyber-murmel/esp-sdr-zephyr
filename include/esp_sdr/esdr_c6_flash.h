/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Keep the ESP32-C6 behind a P4 (the WHY2025 badge) on the image the P4 build carries
 * (CONFIG_ESDR_C6_IMAGE): the P4 puts the C6 into its ROM loader, asks it for the MD5 of the image
 * range of its flash, writes the image on a mismatch, then restarts the C6 into its app. The
 * protocol is esdr_c6_rom.h's; the wiring is zephyr,user's c6-enable-gpios, c6-download-gpios and
 * c6-rom-uart (the P4's UART on the C6's UART0), see doc/apps/why2025.md.
 */

#ifndef ESDR_C6_FLASH_H_
#define ESDR_C6_FLASH_H_

#include <stdbool.h>

/* Results of esdr_c6_update() besides a negative errno. */
#define ESDR_C6_UPDATE_NONE 0    /* nothing to check: restarted the C6 only */
#define ESDR_C6_UPDATE_MATCHED 1 /* the C6 had the image: restarted */
#define ESDR_C6_UPDATE_WRITTEN 2 /* the image was written and verified: restarted */

/*
 * The C6 running the embedded image, whatever state it was left in. Boot calls this with force
 * false: it only checks the C6 when CONFIG_ESDR_C6_UPDATE_AT_BOOT is on. With force true it also
 * checks when that is off, and writes the image though the MD5 matches. Without an embedded image
 * (or a wired UART) it is esdr_c6_restart(). The C6 is restarted whatever the outcome, so after
 * an error it runs what it had, or sits in its ROM loader. Takes seconds when it writes. Must not
 * run while the radio link or esdr_usb_to_c6() is using the C6.
 */
int esdr_c6_update(bool force);

#endif /* ESDR_C6_FLASH_H_ */
