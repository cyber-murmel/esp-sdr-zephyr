/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Dump banks of the S3 engine. The capture bank is SRAM bank 2 (MAC_DUMP_USAGE bit 2);
 * CONFIG_ZSDR_BANK1 adds bank 1 (bit 1) for DAC ping-pong and captures, and
 * CONFIG_ZSDR_RING bank 0 (bit 0) for the continuous ring, banks 1 and 2 keeping their
 * roles. While the dump engine owns a bank the CPUs cannot reach any of it, so nothing else
 * may live in these. Lowering _heap_sentry keeps the libc malloc arena below them.
 */

__zsdr_bank_org = 0x3fcd0000;
__zsdr_bank_len = 0x10000;

#if defined(CONFIG_ZSDR_RING)
__zsdr_bank0_org = 0x3fcb0000;

/*
 * Bank 0 is only reserved, not a section: an image whose ring may stay off
 * (apps/multiapp) places buffers there that are used only while it is off.
 */
__zsdr_bank0_start = __zsdr_bank0_org;
__zsdr_bank0_end = __zsdr_bank0_org + __zsdr_bank_len;
#endif

#if defined(CONFIG_ZSDR_BANK1)
__zsdr_bank1_org = 0x3fcc0000;

.zsdr_bank1 __zsdr_bank1_org (NOLOAD) :
{
	__zsdr_bank1_start = .;
	. += __zsdr_bank_len;
	__zsdr_bank1_end = .;
}
#endif

.zsdr_bank __zsdr_bank_org (NOLOAD) :
{
	__zsdr_bank_start = .;
	. += __zsdr_bank_len;
	__zsdr_bank_end = .;
}

/*
 * Internal SRAM between the capture bank and the bootloader's loader segment
 * (bank 3 below its ROM data; the engine never owns it). Not zeroed at boot.
 */
.zsdr_high __zsdr_bank_end (NOLOAD) :
{
	__zsdr_high_start = .;
	*(.zsdr_high .zsdr_high.*)
	__zsdr_high_end = .;
}

#if defined(CONFIG_ZSDR_RING)
_heap_sentry = __zsdr_bank0_org;
ASSERT(_end <= __zsdr_bank0_org, "zsdr: DRAM image overlaps the ring banks")
ASSERT(__zsdr_bank0_end == __zsdr_bank1_org && __zsdr_bank1_end == __zsdr_bank_org,
       "zsdr: ring banks not contiguous")
#elif defined(CONFIG_ZSDR_BANK1)
_heap_sentry = __zsdr_bank1_org;
ASSERT(_end <= __zsdr_bank1_org, "zsdr: DRAM image overlaps the transmit bank")
ASSERT(__zsdr_bank1_end == __zsdr_bank_org,
       "zsdr: transmit bank not right below the capture bank")
#else
_heap_sentry = __zsdr_bank_org;
ASSERT(_end <= __zsdr_bank_org, "zsdr: DRAM image overlaps the capture bank")
#endif
_libc_heap_size = _heap_sentry - _end;

ASSERT(__zsdr_bank_end <= DRAM_USER_END, "zsdr: capture bank beyond user DRAM")
ASSERT(__zsdr_high_end <= DRAM_USER_END, "zsdr: high buffers beyond user DRAM")
