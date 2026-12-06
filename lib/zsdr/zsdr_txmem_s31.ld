/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * S31 transmit layout (CONFIG_ZSDR_S31_TXMEM): TCM groups 1 and 2 (0x2F020000 to 0x2F060000)
 * belong to the DAC banks, the image (text, data, bss, heap) is in group 0 and everything
 * uninitialized (net_buf pools, thread and interrupt stacks, kernel heaps, app buffers) in group 3
 * up to the ROM boot stack.
 *
 * A RAM_SECTIONS snippet: it comes ahead of the SoC script's .dram0.noinit, whose catch-all
 * *(.noinit.*) would take these inputs first (ld gives an input section to the first statement
 * that matches). That one stays empty. Kconfig keeps out what the SoC script puts elsewhere or
 * ahead of this: USERSPACE (.user_stacks, app_smem), LLEXT heaps, and the network .noinit that
 * ESP32_WIFI_NET_ALLOC_SPIRAM sends to PSRAM.
 *
 * With CONFIG_ZSDR_S31_TXMEM_PSRAM the stacks of the threads that have slack (below) are taken
 * out ahead of that and put into PSRAM, in an output section of their own at the start of the
 * external RAM, ahead of the SoC script's .ext_ram.data (heap, bss and the app's
 * ZSDR_PSRAM_NOINIT data). Each is a section of its own, named by the file that defines it and
 * a counter, so the counter is part of the pattern: scripts/tcm_groups.py --tx checks the result.
 * Only for an image in which none of those threads (main, the shell, the work queue) touches the flash
 * after boot: the flash driver turns the cache off during a flash operation and a thread with its
 * stack in PSRAM stalls (doc/dev/code-placement.md). apps/vrt_49_2 uses no file system, settings
 * storage or flash call; an app that does must leave those stacks internal or in LP RAM.
 */

#if defined(CONFIG_ZSDR_S31_TXMEM_PSRAM)
.zsdr_psram (NOLOAD) :
{
	__zsdr_psram_start = .;
	/* the main thread: the stream's control thread (chain on and off, the report) */
	*(.noinit.*kernel/init.c.1)
	*(.noinit.*kernel/system_work_q.c.*)
	*(.noinit.*subsys/logging/log_core.c.*)
	/* the shell's stack only: its history heap is a k_heap, set up at PRE_KERNEL_1 priority 30, before
	 * esp_ldo_psram_init (priority 40) makes PSRAM accessible (a store fault at boot) */
	*(.noinit.*subsys/shell/backends/shell_uart.c.1)
	*(.noinit.*subsys/net/ip/net_mgmt.c.*)
	*(.noinit.*subsys/net/ip/net_tc.c.*)
#if defined(CONFIG_ZSDR_S31_TXMEM_NETTX_PSRAM)
	/* Needs the EMAC driver's mixed bursts (DMABMR MB): with fixed bursts every frame over 256 bytes
	 * underflows the TX FIFO (Kconfig help of CONFIG_ZSDR_S31_TXMEM_NETTX_PSRAM).
	 * The transmit data buffers and their net_buf records (net_pkt.c.7, .6). Not the net_pkt slab: the free
	 * lists of slabs are built by a kernel init hook before PRE_KERNEL_1, when PSRAM is not accessible yet */
	*(.noinit.*subsys/net/ip/net_pkt.c.7)
	*(.noinit.*subsys/net/ip/net_pkt.c.6)
#endif
	. = ALIGN(64);
	__zsdr_psram_end = .;
} > ext_dram_seg

#endif

__zsdr_grp3_org = 0x2F060000;
__zsdr_grp3_max = 0x2F07AFB0;
__zsdr_grp0_max = 0x2F020000;

#if defined(CONFIG_ZSDR_S31_HDX)
/*
 * Half duplex (CONFIG_ZSDR_S31_HDX): the receive mode's data in TCM group 1, one of the two DAC banks
 * (group 2 holds the diag16 ring, .zsdr_ring in zsdr_bank_s31.ld). Nothing in it lives across a
 * transmit run, which zeroes both groups: the receive threads, their stacks, the staging cells and the ring's
 * descriptors exist only while the receive mode does, and the code that starts it builds them afresh.
 * The input sections are named .zsdr_hdx_rx.<n> (zsdr_place.h, the category RXMODE); no other pattern of
 * the image matches them (.noinit.* below does not: the names differ).
 */
__zsdr_hdx_org = 0x2F020000;
__zsdr_hdx_max = 0x2F040000;

.zsdr_hdx_rx __zsdr_hdx_org (NOLOAD) :
{
	__zsdr_hdx_start = .;
	*(.zsdr_hdx_rx)
	*(.zsdr_hdx_rx.*)
	. = ALIGN(64);
	__zsdr_hdx_end = .;
}

ASSERT(__zsdr_hdx_end <= __zsdr_hdx_max, "zsdr hdx: the receive mode's data reach TCM group 2 (the ring)")
ASSERT(__zsdr_ring_start == __zsdr_hdx_max, "zsdr hdx: the diag16 ring is not exactly TCM group 2 (ZSDR_DIAG16_RING_KB 128)")
#endif

.zsdr_grp3 __zsdr_grp3_org (NOLOAD) :
{
	__zsdr_grp3_start = .;
#if defined(CONFIG_ZSDR_S31_HDX)
	/*
	 * 64 bytes the library fills with a pattern and checks at every mode switch (zsdr_hdx.c): where the dump
	 * engine would start writing if it ever owned group 3, or what runs over from below it. The group's own
	 * stacks and pools follow.
	 */
	__zsdr_hdx_guard3 = .;
	. += 64;
	__zsdr_hdx_guard3_end = .;
#endif
	*(.noinit)
	*(.noinit.*)
	. = ALIGN(16);
	__zsdr_grp3_end = .;
}

/* The libc arena gets what group 0 has left. */
_heap_sentry = __zsdr_grp0_max;
_libc_heap_size = _heap_sentry - _end;

ASSERT(_end <= __zsdr_grp0_max, "zsdr txmem: image end is not below TCM group 1")
ASSERT(__zsdr_grp3_end <= __zsdr_grp3_max, "zsdr txmem: group 3 reaches the ROM boot stack")
ASSERT(__zsdr_grp3_start == __zsdr_grp3_org, "zsdr txmem: group 3 section moved")
/* What must never reach PSRAM or LP RAM (global symbols only; scripts/tcm_groups.py --tx checks the static ones,
 * kheap_*, _k_mem_slab_buf_*, the idle stacks, after the link): the interrupt stacks and the system heap */
ASSERT(z_interrupt_stacks >= 0x2F000000 && z_interrupt_stacks < 0x2F080000, "zsdr txmem: interrupt stacks outside internal RAM")
ASSERT(kheap__system_heap >= 0x2F000000 && kheap__system_heap < 0x2F080000, "zsdr txmem: system heap outside internal RAM")
