/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Cold, plain data out of group 0 into LP RAM (not zeroed at boot, slow, no DMA, no atomics): group 0 is the
 * transmit layout's 128 KiB, full to the last 392 bytes, and the receive mode needs about 2 KB more. A RAM_SECTIONS
 * snippet: it comes before the SoC script's .dram0.bss, so these input sections are taken here.
 * Only what is written before it is read.
 */

.esp_sdr_hdx_lp (NOLOAD) :
{
	. = ALIGN(4);
	/* the shell's output buffer (shell_uart.c): the shell writes it before it prints it */
	*libzephyr.a:shell_uart.c.obj(.bss.shell_uartshell_uart_out_buffer)
	. = ALIGN(4);
} > lp_ram_seg
