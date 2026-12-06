/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Capture bank of the S31 dump engine: the upper 128 KiB group of the TCM (0x2F060000), which the
 * engine owns while it writes (HP_SYSTEM_TCM_DATA_DUMP_CTRL_REG), ROM data at its top included.
 * The bank proper ends well below that data (zsdr_s31.c). Nothing of the image may live in the
 * group, and lowering _heap_sentry keeps the libc malloc arena out of it.
 */

__zsdr_bank_org = 0x2F060000;
__zsdr_bank_len = 0x1A010;

#if defined(CONFIG_ZSDR_S31_TXMEM)
/* Transmit layout: group 3 is the image's (zsdr_txmem_s31.ld), the capture bank is off. */
__zsdr_bank_start = __zsdr_bank_org;
__zsdr_bank_end = __zsdr_bank_org;
#else
.zsdr_bank __zsdr_bank_org (NOLOAD) :
{
	__zsdr_bank_start = .;
	. += __zsdr_bank_len;
	__zsdr_bank_end = .;
}
#endif

#if defined(CONFIG_ZSDR_DIAG16)
/* The gapless ring (zsdr_diag16.c) below the bank, not zeroed at boot. */
.zsdr_ring (__zsdr_bank_org - CONFIG_ZSDR_DIAG16_RING_KB * 1024) (NOLOAD) :
{
	__zsdr_ring_start = .;
	. += CONFIG_ZSDR_DIAG16_RING_KB * 1024;
}
#endif

#if defined(CONFIG_ZSDR_S31_GROUP2)
/*
 * TCM group 2, the 128 KiB below the bank: the DAC reader plays from its first word
 * (zsdr_replay.c) and the dump ring takes turns between it and the bank's group
 * (zsdr_dumpring.c), each while the engine owns it and the CPU runs on, so no part of the
 * image may be there. The DIAG16 ring, where there is one, shares it: they exclude each other.
 */
#if defined(CONFIG_ZSDR_DIAG16) || defined(CONFIG_ZSDR_S31_TXMEM)
__zsdr_group2_start = 0x2F040000;
#else
.zsdr_group2 0x2F040000 (NOLOAD) :
{
	__zsdr_group2_start = .;
	. += 0x20000;
}
#endif
#endif

#if defined(CONFIG_ZSDR_S31_GROUP1)
__zsdr_image_end_max = 0x2F020000;
#elif defined(CONFIG_ZSDR_DIAG16) && defined(CONFIG_ZSDR_S31_GROUP2)
__zsdr_image_end_max = MIN(__zsdr_ring_start, 0x2F040000);
#elif defined(CONFIG_ZSDR_DIAG16)
__zsdr_image_end_max = __zsdr_ring_start;
#elif defined(CONFIG_ZSDR_S31_GROUP2)
__zsdr_image_end_max = __zsdr_group2_start;
#else
__zsdr_image_end_max = __zsdr_bank_org;
#endif

_heap_sentry = __zsdr_image_end_max;
_libc_heap_size = _heap_sentry - _end;

ASSERT(_end <= __zsdr_image_end_max,
       "zsdr: DRAM image overlaps the ring, group 2 or capture bank")
ASSERT(__zsdr_bank_end <= 0x2F07AFB0, "zsdr: capture bank reaches the ROM boot stack")
