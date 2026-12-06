/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See ubt_dev.h.
 */

#include "ubt_dev.h"

void ubt_dev_reset(struct ubt_dev *dev)
{
	dev->hop_mode = HOP_NONE;
	dev->do_hop = 0;
	dev->channel = 2441;
	dev->requested_channel = 0;
	dev->le_adv_channel = 2402;
	dev->mode = MODE_IDLE;
	dev->requested_mode = MODE_IDLE;
	dev->jam_mode = JAM_NONE;
	dev->ego_mode = 0;
	dev->modulation = MOD_BT_BASIC_RATE;
	dev->low_freq = 2400;
	dev->high_freq = 2483;
	dev->rssi_threshold = -30;
	dev->cs_threshold_req = -120;
	dev->target.address = 0;
	dev->target.syncword = 0;
	dev->cfg_gen++;
}
