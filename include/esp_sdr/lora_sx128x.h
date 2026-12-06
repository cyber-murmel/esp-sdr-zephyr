/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Extensions of the SX1280 LoRa driver (drivers/lora/sx128x) beyond the Zephyr LoRa API: the
 * packet and modulation options lora_modem_config lacks, raw register access and a few
 * measurements. The driver is adapted from Zephyr pull request #120893.
 */

#ifndef ESP_SDR_LORA_SX128X_H_
#define ESP_SDR_LORA_SX128X_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Default of @ref sx128x_ext::sync_word, the private network value */
#define SX128X_SYNC_WORD_DEFAULT 0x1424

/**
 * Options the next lora_config(), lora_send() and lora_recv() apply on top of the
 * struct lora_modem_config. They take effect once sx128x_set_ext() has been called; before
 * that, the lora_modem_config fields decide.
 */
struct sx128x_ext {
	/** Implicit header: no header on air, the length is @ref payload_len for TX and RX */
	bool implicit_header;
	/** Payload length of an implicit header packet; a send of another length gives -EINVAL */
	uint8_t payload_len;
	/** Append and check the 16 bit payload CRC */
	bool crc;
	/** Invert the I and Q signals */
	bool iq_inverted;
	/** Long interleaving: 0 for off, else 5, 6 or 8 for coding rate 4/5 LI, 4/6 LI or 4/8 LI */
	uint8_t li_cr;
	/** 16 bit value of the sync word register; 0 takes it from the lora_modem_config */
	uint16_t sync_word;
};

/** Fill @p ext with what lora_modem_config gives by default: explicit header, CRC, 0x1424 */
static inline void sx128x_ext_default(struct sx128x_ext *ext)
{
	*ext = (struct sx128x_ext){
		.crc = true,
		.sync_word = SX128X_SYNC_WORD_DEFAULT,
	};
}

/**
 * @brief Set the extension options
 *
 * They are written to the chip at the next lora_config(), lora_send() or lora_recv().
 *
 * @retval 0 on success
 * @retval -EINVAL for a li_cr other than 0, 5, 6 or 8, or an implicit header with a zero length
 * @retval -EBUSY while a transmission or reception runs
 */
int sx128x_set_ext(const struct device *dev, const struct sx128x_ext *ext);

/** Read one register at any 16 bit address */
int sx128x_read_reg(const struct device *dev, uint16_t addr, uint8_t *val);

/** Write one register at any 16 bit address */
int sx128x_write_reg(const struct device *dev, uint16_t addr, uint8_t val);

/**
 * @brief RSSI and SNR of the last received packet
 *
 * @param rssi_dbm Signal strength in dBm, 1 dB steps
 * @param snr_qdb Signal to noise ratio in quarter dB
 *
 * The values are stored when the reception is read out, so they are valid from then until the
 * next one, also inside a lora_recv_async() callback.
 */
int sx128x_get_packet_status(const struct device *dev, int16_t *rssi_dbm, int8_t *snr_qdb);

/**
 * @brief Receptions dropped for a CRC or a header error
 *
 * Counters since boot. lora_recv() reports both as -EIO; the counters tell which. After a CRC
 * error sx128x_get_packet_status() holds the values of the dropped packet.
 */
int sx128x_get_rx_errors(const struct device *dev, uint32_t *crc_errors, uint32_t *header_errors);

/**
 * @brief Frequency error of the last received packet
 *
 * @param bw_hz Actual bandwidth of the packet in Hz: 203125, 406250, 812500 or 1625000
 * @param frequency_error_hz Frequency error in Hz, as the chip's FEI registers (0x954 to 0x956)
 *        give it
 */
int sx128x_get_fei_hz(const struct device *dev, uint32_t bw_hz, int32_t *frequency_error_hz);

/**
 * @brief Transmit an endless LoRa preamble on the configured channel
 *
 * Ends at sx128x_standby(). The power is the configured one, clamped as for any transmission.
 *
 * @retval -EBUSY if the radio is busy
 * @retval -EINVAL if the radio is not configured
 */
int sx128x_tx_continuous_preamble(const struct device *dev);

/**
 * @brief Stop whatever the radio does and leave it in standby
 *
 * Both RF switch lines go low. A blocked lora_send() or lora_recv() returns -ECANCELED, a
 * lora_send_async() signal is raised with -ECANCELED and a lora_recv_async() reception ends.
 */
int sx128x_standby(const struct device *dev);

#ifdef __cplusplus
}
#endif

#endif /* ESP_SDR_LORA_SX128X_H_ */
