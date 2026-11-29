/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ESP32-S31 with MCUboot: stop everything that writes or owns memory before any software reset. The reset
 * (esp_restart_noos()) resets the two CPUs only: the peripherals, the TCM ownership and the DMA go on. MCUboot's
 * second stage is loaded by the ROM into TCM (data from 0x2F03F250 in group 1, code from 0x2F05AB00 in group 2 to
 * 0x2F065142 in group 3), where an image has the DAC banks, the receive ring and the buffers, so that after a reset
 * a run that goes on hangs the boot (seen on the board for the ring: "SHA-256 comparison failed", then an illegal
 * instruction, apps/multiapp/src/reboot_s31.c). Every sys_reboot() ends in sys_arch_reboot(), which the link wraps
 * (lib/app_common/reboot_s31.cmake, which an app includes): the shell's `kernel reboot`, a fatal error with
 * CONFIG_RESET_ON_FATAL_ERROR, and any code that calls sys_reboot(). Without CONFIG_REBOOT an image has no software
 * reset and the file is not built. A hardware or watchdog reset runs no software and can still hit it.
 *
 * What is stopped depends on what the image has: the dump engine with its group ownership and the DAC reader
 * (esp_sdr_s31_halt(), with CONFIG_ESP_SDR, which also stalls the other core), the receive ring (CONFIG_ESP_SDR_DIAG16:
 * PARLIO into AXI GDMA channel 0, esp_sdr_diag16.c) and the Ethernet MAC's receive and transmit DMA (the board's
 * devicetree has it okay: descriptors and buffers in group 3).
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/sys_io.h>

#if defined(CONFIG_ESP_SDR_DIAG16)
#include <hal/axi_dma_ll.h>
#include <hal/parlio_ll.h>
#endif

extern void __real_sys_arch_reboot(int type);
#if defined(CONFIG_ESP_SDR)
void esp_sdr_s31_halt(void);
#endif

/* The MAC's registers (modules/zephyr/drivers/ethernet/dwc_mac/eth_dwmac_priv.h: DWMAC_MACCR, DWMAC_DMASR, DWMAC_DMAOMR) */
#define EMAC_NODE    DT_NODELABEL(eth)
#define EMAC_BASE    DT_REG_ADDR(EMAC_NODE)
#define EMAC_MACCR   (EMAC_BASE + 0x0000U)
#define EMAC_MACCR_RE BIT(2)
#define EMAC_MACCR_TE BIT(3)
#define EMAC_DMASR   (EMAC_BASE + 0x1014U)
#define EMAC_DMASR_RS GENMASK(19, 17)
#define EMAC_DMASR_TS GENMASK(22, 20)
#define EMAC_DMAOMR  (EMAC_BASE + 0x1018U)
#define EMAC_DMAOMR_SR BIT(1)
#define EMAC_DMAOMR_ST BIT(13)
/* The DMA finishes the frame it is on: a few frames' time at most (1500 B take 12 us at 1 Gb/s) */
#define EMAC_STOP_SPINS 20000U

/*
 * The MAC receives into the descriptors' buffers in group 3 and sends from them; stopped (the receiver first, so that no
 * new frame starts), until both DMA engines report "stopped". Only once the driver has set it up: before that its clock
 * may be off and the registers must not be read, and no DMA runs.
 */
static void emac_stop(void)
{
#if DT_NODE_HAS_STATUS(EMAC_NODE, okay) && defined(CONFIG_ETH_ESP32_DWC_ETHER_1000)
	if (!device_is_ready(DEVICE_DT_GET(EMAC_NODE))) {
		return;
	}
	sys_write32(sys_read32(EMAC_MACCR) & ~EMAC_MACCR_RE, EMAC_MACCR);
	sys_write32(sys_read32(EMAC_DMAOMR) & ~(EMAC_DMAOMR_SR | EMAC_DMAOMR_ST), EMAC_DMAOMR);
	for (unsigned int i = 0U; i < EMAC_STOP_SPINS; i++) {
		if ((sys_read32(EMAC_DMASR) & (EMAC_DMASR_RS | EMAC_DMASR_TS)) == 0U) {
			break;
		}
	}
	sys_write32(sys_read32(EMAC_MACCR) & ~EMAC_MACCR_TE, EMAC_MACCR);
#endif
}

/*
 * The ring's DMA, as apps/multiapp/src/reboot_s31.c stops it: only if a run is going (it enables the PARLIO receive clock and
 * clears it again at its end, so a clear clock bit, or a gated bus clock whose registers must not be read, means nothing to stop).
 */
static void ring_stop(void)
{
#if defined(CONFIG_ESP_SDR_DIAG16)
	if (HP_SYS_CLKRST.parlio_ctrl0.reg_parlio_sys_clk_en &&
	    HP_SYS_CLKRST.parlio_rx_ctrl0.reg_parlio_rx_clk_en) {
		parlio_ll_rx_start_soft_recv(&PARL_IO, false);
		parlio_ll_rx_start(&PARL_IO, false);
		if (HP_SYS_CLKRST.axi_pdma_ctrl0.reg_axi_pdma_sys_clk_en) {
			axi_dma_ll_rx_stop(AXI_DMA_LL_GET_HW(0), 0U);
			axi_dma_ll_rx_disconnect_all(AXI_DMA_LL_GET_HW(0), 0U);
		}
	}
#endif
}

void __wrap_sys_arch_reboot(int type)
{
#if defined(CONFIG_ESP_SDR)
	/* The other core first (inside esp_sdr_s31_halt()): nothing on it starts a run again behind the stops. */
	esp_sdr_s31_halt();
#endif
	ring_stop();
	emac_stop();
	__real_sys_arch_reboot(type);
}
