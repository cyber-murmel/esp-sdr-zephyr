/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Capture bank of the C5 dump engine: all of SRAM block 1 (128 KiB at
 * 0x40820000, usage bit 9). Owning the block takes all of it from the CPU;
 * the samples land 64 KiB into it (MAC_DUMP_ALLOC). Included among the RAM
 * sections: code and initialized data stay below it in block 0, the
 * sections linked after it (the rest of .noinit, .bss, the libc heap) move
 * to block 2, above it.
 */

__zsdr_bank_org = 0x40820000;
__zsdr_bank_len = 0x20000;

/* Network and Wi-Fi driver stacks and buffers fill block 0 up, to balance the halves. */
.zsdr_low (NOLOAD) :
{
	. = ALIGN(8);
	*libsubsys__net__ip.a:(.noinit .noinit.*)
	*libdrivers__wifi.a:(.noinit .noinit.*)
	__zsdr_low_end = .;
} GROUP_NOLOAD_LINK_IN(RAMABLE_REGION, RAMABLE_REGION)

.zsdr_bank __zsdr_bank_org (NOLOAD) :
{
	. += __zsdr_bank_len / 2;
	__zsdr_bank_start = .;
	. += __zsdr_bank_len / 2;
	__zsdr_bank_end = .;
} GROUP_NOLOAD_LINK_IN(RAMABLE_REGION, RAMABLE_REGION)

/* Buffers the CPU must reach during a capture. Not zeroed at boot. */
.zsdr_high (NOLOAD) :
{
	__zsdr_high_start = .;
	*(.zsdr_high .zsdr_high.*)
	__zsdr_high_end = .;
} GROUP_NOLOAD_LINK_IN(RAMABLE_REGION, RAMABLE_REGION)

ASSERT(__zsdr_low_end <= __zsdr_bank_org, "zsdr: code and data overlap the capture bank")
ASSERT(__zsdr_high_start >= __zsdr_bank_end, "zsdr: high buffers below the capture bank")
