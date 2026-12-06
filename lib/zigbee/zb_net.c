/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Network layer, phase 2 part: see include/zigbee/zb_net.h.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/random/random.h>

#include <zigbee/mt.h>
#include <zigbee/zb_net.h>

#include "zb_net_priv.h"

#define BDB_NOTIFY_REMAINING 0x04
#define SCAN_EXP             3
/* A BDB steering window (Z-Stack opens joining for 180 s). */
#define STEERING_SECONDS     180
#define BEACONS_PER_AREQ     8

struct znp_nv_key zbn_exkey(uint8_t item, uint16_t sub)
{
	return (struct znp_nv_key){.sys = ZNP_NV_SYS_ZSTACK, .item = item, .sub = sub};
}

static bool nv_read(struct zb_net *net, uint16_t id, void *buf, uint16_t len)
{
	return znp_nv_len(net->nv, znp_nv_osal(id)) == len &&
	       znp_nv_read(net->nv, znp_nv_osal(id), 0, buf, len) == (int)len;
}

static void nv_put(struct zb_net *net, uint16_t id, const void *buf, uint16_t len)
{
	(void)znp_nv_set(net->nv, znp_nv_osal(id), buf, len);
}

static void nv_put8(struct zb_net *net, uint16_t id, uint8_t value)
{
	nv_put(net, id, &value, 1);
}

static bool all_equal(const uint8_t *bytes, size_t len, uint8_t value)
{
	for (size_t i = 0; i < len; i++) {
		if (bytes[i] != value) {
			return false;
		}
	}
	return true;
}

/* Keys and seeds only ever come from the cryptographic generator. */
static int random_bytes(void *buf, size_t len)
{
	return sys_csrand_get(buf, len);
}

/* ------------------------------------------------------------------------------------------ */
/* NIB */

/* A NIB with Z-Stack 3.30's defaults for a running coordinator on @p channel, @p pan. */
static void nib_build(uint8_t nib[ZB_NIB_LEN], const struct zb_net *net, uint8_t channel, uint16_t pan,
		      const uint8_t epid[8], uint32_t channels)
{
	memset(nib, 0, ZB_NIB_LEN);
	nib[1] = 5;  /* PassiveAckTimeout */
	nib[2] = 2;  /* MaxBroadcastRetries */
	nib[3] = 20; /* MaxChildren */
	nib[4] = 20; /* MaxDepth */
	nib[5] = 6;  /* MaxRouters */
	nib[7] = 30; /* BroadcastDeliveryTime */
	nib[9] = 3;  /* RouteDiscRetries */
	nib[11] = 1; /* SecureAllFrames */
	nib[ZB_NIB_SECURITY_LEVEL] = 5;
	nib[13] = 1;    /* SymLink */
	nib[14] = 0x8F; /* CapabilityFlags */
	mt_put_u16(&nib[16], 0x01F4); /* TransactionPersistenceTime */
	nib[18] = 2;                  /* nwkProtocolVersion */
	nib[19] = 5;                  /* RouteDiscoveryTime */
	nib[20] = 30;                 /* RouteExpiryTime */
	mt_put_u16(&nib[ZB_NIB_DEV_ADDR], 0x0000);
	nib[ZB_NIB_CHANNEL] = channel;
	mt_put_u16(&nib[ZB_NIB_COORD_ADDR], 0x0000);
	memcpy(&nib[ZB_NIB_COORD_EXT], net->eui, 8);
	mt_put_u16(&nib[ZB_NIB_PAN_ID], pan);
	nib[ZB_NIB_STATE] = ZB_NWK_ROUTER;
	mt_put_u32(&nib[ZB_NIB_CHANNEL_LIST], channels);
	nib[44] = 15; /* beaconOrder */
	nib[45] = 15; /* superFrameOrder */
	nib[46] = 5;  /* scanDuration */
	memcpy(&nib[ZB_NIB_EPID], epid, 8);
	nib[ZB_NIB_KEY_LOADED] = 1;
	nib[102] = 15;  /* nwkLinkStatusPeriod */
	nib[103] = 3;   /* nwkRouterAgeLimit */
	nib[105] = 1;   /* nwkIsConcentrator */
	nib[106] = 120; /* nwkConcentratorDiscoveryTime */
	nib[107] = 30;  /* nwkConcentratorRadius */
	nib[108] = 1;   /* nwkAllFresh */
}

/* Network parameters from NV, if a formed network is stored. */
static bool load_network(struct zb_net *net)
{
	uint8_t nib[ZB_NIB_LEN], key[ZB_KEYDESC_LEN], on_network = 0;
	uint16_t pan;
	uint8_t channel;

	if (!nv_read(net, ZB_NV_NIB, nib, sizeof(nib)) || !nv_read(net, ZB_NV_BDB_NODE_IS_ON_NETWORK, &on_network, 1) ||
	    on_network != 1U || !nv_read(net, ZB_NV_NWK_ACTIVE_KEY_INFO, key, sizeof(key))) {
		return false;
	}
	channel = nib[ZB_NIB_CHANNEL];
	pan = mt_get_u16(&nib[ZB_NIB_PAN_ID]);
	if (channel < 11U || channel > 26U || pan == 0U || pan >= 0xFFFEU || nib[ZB_NIB_KEY_LOADED] != 1U) {
		return false;
	}
	net->channel = channel;
	net->pan = pan;
	memcpy(net->epid, &nib[ZB_NIB_EPID], 8);
	net->upd = nib[ZB_NIB_UPDATE_ID];
	return true;
}

/* ------------------------------------------------------------------------------------------ */
/* Children and association policy */

struct zb_child *zbn_child_by_ext(struct zb_net *net, const uint8_t ext[8])
{
	for (int i = 0; i < ZB_NET_MAX_CHILDREN; i++) {
		if (net->children[i].used && memcmp(net->children[i].ext, ext, 8) == 0) {
			return &net->children[i];
		}
	}
	return NULL;
}

struct zb_child *zbn_child_by_nwk(struct zb_net *net, uint16_t nwk)
{
	for (int i = 0; i < ZB_NET_MAX_CHILDREN; i++) {
		if (net->children[i].used && net->children[i].nwk == nwk) {
			return &net->children[i];
		}
	}
	return NULL;
}

static size_t child_count(const struct zb_net *net)
{
	size_t count = 0;

	for (int i = 0; i < ZB_NET_MAX_CHILDREN; i++) {
		count += net->children[i].used ? 1U : 0U;
	}
	return count;
}

/* AddrMgrUserType bits: Assoc is ours, Security and the rest belong to the key tables. */
#define ADDRMGR_ASSOC    BIT(0)
#define ADDRMGR_SECURITY BIT(1)

static bool addrmgr_read(struct zb_net *net, int idx, uint8_t entry[ZB_ADDRMGR_LEN])
{
	return znp_nv_read(net->nv, zbn_exkey(ZB_NVEX_ADDRMGR, (uint16_t)idx), 0, entry, ZB_ADDRMGR_LEN) ==
	       (int)ZB_ADDRMGR_LEN;
}

/* The ADDRMGR entry of a child: Assoc set while it is a child, cleared when it is not. */
void zbn_child_persist(struct zb_net *net, int idx)
{
	const struct zb_child *child = &net->children[idx];
	uint8_t entry[ZB_ADDRMGR_LEN];
	bool mine = child->used && !child->tentative;

	if (!addrmgr_read(net, idx, entry)) {
		memset(entry, 0xFF, sizeof(entry));
	}
	if (mine) {
		entry[0] = (entry[0] == 0xFFU ? 0U : entry[0]) | ADDRMGR_ASSOC;
		entry[0] = child->authorized ? (entry[0] | ADDRMGR_SECURITY) : (entry[0] & ~ADDRMGR_SECURITY);
		entry[1] = 0xFF; /* alignment padding */
		mt_put_u16(&entry[2], child->nwk);
		memcpy(&entry[4], child->ext, 8);
	} else if (entry[0] != 0xFFU && (entry[0] & ~ADDRMGR_ASSOC) != 0U) {
		entry[0] &= ~ADDRMGR_ASSOC; /* still a key table entry */
	} else {
		memset(entry, 0xFF, sizeof(entry));
	}
	(void)znp_nv_set(net->nv, zbn_exkey(ZB_NVEX_ADDRMGR, (uint16_t)idx), entry, sizeof(entry));
}

/* Only entries with the Assoc bit are children; the host's other entries stay its own. */
static void load_children(struct zb_net *net)
{
	memset(net->children, 0, sizeof(net->children));
	for (int i = 0; i < ZB_NET_MAX_CHILDREN; i++) {
		uint8_t entry[ZB_ADDRMGR_LEN];

		if (!addrmgr_read(net, i, entry) || entry[0] == 0xFFU || (entry[0] & ADDRMGR_ASSOC) == 0U ||
		    mt_get_u16(&entry[2]) == 0xFFFFU) {
			continue;
		}
		net->children[i] = (struct zb_child){.used = true,
						   .authorized = (entry[0] & ADDRMGR_SECURITY) != 0U,
						   .nwk = mt_get_u16(&entry[2]),
						   .cap = 0x8E};
		memcpy(net->children[i].ext, &entry[4], 8);
	}
}

/* A table slot that is neither a child nor held by a host-written key table entry. */
static int free_slot(struct zb_net *net)
{
	for (int i = 0; i < ZB_NET_MAX_CHILDREN; i++) {
		uint8_t entry[ZB_ADDRMGR_LEN];

		if (!net->children[i].used && (!addrmgr_read(net, i, entry) || entry[0] == 0xFFU)) {
			return i;
		}
	}
	return -1;
}

static void update_capacity(struct zb_net *net)
{
	bool room = free_slot(net) >= 0;

	(void)zb_mac_set_capacity(net->mac, room, room);
}

static uint8_t net_assoc_req(void *ctx, const uint8_t ext[8], uint8_t cap, uint16_t *short_addr)
{
	struct zb_net *net = ctx;
	struct zb_child *child;
	uint8_t status = ZB_ASSOC_OK;

	k_mutex_lock(&net->lock, K_FOREVER);
	child = zbn_child_by_ext(net, ext);
	if (child != NULL) {
		/* A device that joins again keeps its address, and gets the network key again. */
		child->cap = cap;
		child->tentative = true;
		child->authorized = false;
		child->rx_fc = 0;
		*short_addr = child->nwk;
		goto out;
	}
	{
		int i = free_slot(net);
		uint16_t candidate;

		if (i >= 0) {
			/* Stochastic address assignment: any free address in 0x0001-0xFFF7. */
			do {
				candidate = (uint16_t)sys_rand32_get();
			} while (candidate == 0U || candidate > 0xFFF7U || zbn_child_by_nwk(net, candidate) != NULL);
			net->children[i] =
				(struct zb_child){.used = true, .tentative = true, .nwk = candidate, .cap = cap};
			memcpy(net->children[i].ext, ext, 8);
			*short_addr = candidate;
			update_capacity(net);
			goto out;
		}
	}
	status = ZB_ASSOC_PAN_FULL;
out:
	k_mutex_unlock(&net->lock);
	return status;
}

static void net_assoc_done(void *ctx, const uint8_t ext[8], uint16_t short_addr, bool delivered)
{
	struct zb_net *net = ctx;
	struct zb_child *child;
	int idx = -1;

	k_mutex_lock(&net->lock, K_FOREVER);
	child = zbn_child_by_ext(net, ext);
	if (child != NULL && child->tentative) {
		idx = (int)(child - net->children);
		if (delivered) {
			child->tentative = false;
			zbn_child_persist(net, idx);
		} else {
			memset(child, 0, sizeof(*child));
			zbn_child_persist(net, idx);
			update_capacity(net);
			idx = -1;
		}
	}
	k_mutex_unlock(&net->lock);

	/* The joiner has its address: the trust center now hands it the network key. */
	if (idx >= 0) {
		zbn_tc_join(net, idx);
	}
}

static void net_data_ind(void *ctx, const struct zb_mac_hdr *hdr, const uint8_t *payload, size_t len,
			 uint8_t lqi, int8_t rssi)
{
	ARG_UNUSED(rssi);
	zbn_rx(ctx, hdr, payload, len, lqi);
}

static void net_tick(void *ctx)
{
	zbn_tick(ctx);
}

void zb_net_mac_up(struct zb_net *net, struct zb_mac_up *mac_up)
{
	*mac_up = (struct zb_mac_up){
		.assoc_req = net_assoc_req,
		.assoc_done = net_assoc_done,
		.data_ind = net_data_ind,
		.tick = net_tick,
		.ctx = net,
	};
}

struct zb_child *zb_net_child_by_ext(struct zb_net *net, const uint8_t ext[8])
{
	return zbn_child_by_ext(net, ext);
}

struct zb_child *zb_net_child_by_nwk(struct zb_net *net, uint16_t nwk)
{
	return zbn_child_by_nwk(net, nwk);
}

size_t zb_net_child_count(struct zb_net *net)
{
	return child_count(net);
}

const uint8_t *zb_net_eui(const struct zb_net *net)
{
	return net->eui;
}

/* ------------------------------------------------------------------------------------------ */
/* State, boot, formation */

static void set_state(struct zb_net *net, uint8_t state)
{
	net->dev_state = state;
	if (net->cb.state != NULL) {
		net->cb.state(net->cb.ctx, state);
	}
}

static void report_bdb(struct zb_net *net, uint8_t status, uint8_t mode, uint8_t remaining)
{
	if (net->cb.bdb != NULL) {
		net->cb.bdb(net->cb.ctx, status, mode, remaining);
	}
}

void zb_net_init(struct zb_net *net, struct zb_mac *mac, struct znp_nv *nv_store,
		 const struct zb_net_cb *callbacks)
{
	memset(&net->children, 0, sizeof(net->children));
	memset(&net->job, 0, sizeof(net->job));
	net->mac = mac;
	net->nv = nv_store;
	net->cb = *callbacks;
	net->formed = false;
	net->dev_state = ZB_DEV_HOLD;
	net->bdb_primary = 0;
	net->bdb_secondary = 0;
	k_mutex_init(&net->lock);
}

/* Program the MAC for the stored or new network. */
static int start_mac(struct zb_net *net)
{
	bool room = free_slot(net) >= 0;
	struct zb_beacon_info beacon = {
		.router_cap = room,
		.ed_cap = room,
		.upd = net->upd,
	};
	int ret;

	memcpy(beacon.epid, net->epid, 8);
	zbn_security_load(net);
	ret = zb_mac_start(net->mac, net->pan, net->channel, &beacon);
	if (ret == 0) {
		net->formed = true;
	}
	return ret;
}

int zb_net_boot(struct zb_net *net, const uint8_t default_eui[8])
{
	uint8_t startup_option = 0;

	(void)zb_mac_stop(net->mac);
	net->formed = false;
	net->dev_state = ZB_DEV_HOLD;

	(void)nv_read(net, ZB_NV_STARTUP_OPTION, &startup_option, 1);
	if ((startup_option & ZB_STARTUP_CLEAR_CONFIG) != 0U) {
		zb_nvdef_ensure(net->nv, default_eui, true);
	}
	if ((startup_option & ZB_STARTUP_CLEAR_STATE) != 0U) {
		zb_nvdef_clear_state(net->nv);
	}
	zb_nvdef_ensure(net->nv, default_eui, false);
	if (startup_option != 0U) {
		nv_put8(net, ZB_NV_STARTUP_OPTION, 0);
	}

	if (!nv_read(net, ZB_NV_EXTADDR, net->eui, 8)) {
		memcpy(net->eui, default_eui, 8);
	}
	(void)zb_mac_set_eui(net->mac, net->eui);

	load_children(net);
	if (load_network(net) && start_mac(net) == 0) {
		net->dev_state = ZB_DEV_COORD;
	}
	(void)znp_nv_flush(net->nv);
	return 0;
}

static int popcount_mask(uint32_t mask)
{
	return __builtin_popcount(mask);
}

/* Scan every channel of the mask and pick the one with the fewest networks, then the quietest. */
static int scan_pick_channel(struct zb_net *net, uint32_t mask, uint8_t *picked_channel,
			     size_t *beacon_count)
{
	uint8_t energies[16];
	struct zb_beacon_info *bcn = net->job.beacons;
	int best_nets = INT32_MAX, best_ed = INT32_MAX, ret;

	*picked_channel = 0;
	ret = zb_mac_energy_scan(net->mac, mask, SCAN_EXP, energies);
	if (ret != 0) {
		return ret;
	}
	ret = zb_mac_active_scan(net->mac, mask, SCAN_EXP, bcn, ARRAY_SIZE(net->job.beacons), beacon_count);
	if (ret != 0) {
		return ret;
	}
	/* The energy scan lists only the channels of the mask, in order. */
	for (int channel = 11, i = 0; channel <= 26; channel++) {
		int nets = 0;

		if ((mask & BIT(channel)) == 0U) {
			continue;
		}
		for (size_t k = 0; k < *beacon_count; k++) {
			nets += bcn[k].channel == channel ? 1 : 0;
		}
		if (nets < best_nets || (nets == best_nets && energies[i] < best_ed)) {
			best_nets = nets;
			best_ed = energies[i];
			*picked_channel = (uint8_t)channel;
		}
		i++;
	}
	return *picked_channel == 0U ? -ENOENT : 0;
}

/* PAN ID: the host's, else a random one nobody on the channel uses. */
static uint16_t choose_pan_id(struct zb_net *net, uint8_t channel, size_t beacon_count)
{
	const struct zb_beacon_info *bcn = net->job.beacons;
	uint8_t pan_bytes[2];
	uint16_t pan = nv_read(net, ZB_NV_PANID, pan_bytes, 2) ? mt_get_u16(pan_bytes) : 0xFFFF;
	bool clash;

	if (pan != 0xFFFFU && pan != 0xFFFEU && pan != 0U) {
		return pan;
	}
	do {
		pan = (uint16_t)(sys_rand32_get() & 0x3FFFU);
		clash = pan == 0U;
		for (size_t k = 0; k < beacon_count; k++) {
			clash |= bcn[k].channel == channel && bcn[k].pan == pan;
		}
	} while (clash);
	return pan;
}

/* Extended PAN ID: the host's, else this device's own IEEE address. */
static void choose_extended_pan_id(struct zb_net *net, uint8_t epid[8])
{
	if (!nv_read(net, ZB_NV_APS_USE_EXT_PANID, epid, 8) || all_equal(epid, 8, 0x00) ||
	    all_equal(epid, 8, 0xDD)) {
		memcpy(epid, net->eui, 8);
	}
}

/* Network key: the pre-configured one if the host wrote it, else random. */
static int choose_network_key(struct zb_net *net, uint8_t key[ZB_KEYDESC_LEN])
{
	key[0] = 0; /* key sequence number */
	if (!nv_read(net, ZB_NV_PRECFGKEY, &key[1], 16) || all_equal(&key[1], 16, 0x00)) {
		if (random_bytes(&key[1], 16) != 0) {
			return -EIO;
		}
	}
	return 0;
}

static void forget_children(struct zb_net *net)
{
	for (int i = 0; i < ZB_NET_MAX_CHILDREN; i++) {
		if (net->children[i].used) {
			memset(&net->children[i], 0, sizeof(net->children[i]));
			zbn_child_persist(net, i);
		}
	}
}

/* The marker is written last: a network counts as formed only once everything else is stored. */
static int store_network(struct zb_net *net, const uint8_t *nib, const uint8_t *key,
			 const uint8_t epid[8])
{
	uint8_t secmat[ZB_SECMAT_LEN];
	uint8_t on_network = 1;
	int ret;

	ret = znp_nv_set(net->nv, znp_nv_osal(ZB_NV_NIB), nib, ZB_NIB_LEN);
	ret |= znp_nv_set(net->nv, znp_nv_osal(ZB_NV_NWK_ACTIVE_KEY_INFO), key, ZB_KEYDESC_LEN);
	ret |= znp_nv_set(net->nv, znp_nv_osal(ZB_NV_NWK_ALTERN_KEY_INFO), key, ZB_KEYDESC_LEN);
	ret |= znp_nv_set(net->nv, znp_nv_osal(ZB_NV_EXTENDED_PAN_ID), epid, 8);
	if (znp_nv_len(net->nv, znp_nv_osal(ZB_NV_TCLK_SEED)) != 16U) {
		uint8_t seed[16];

		if (random_bytes(seed, sizeof(seed)) != 0) {
			return -EIO;
		}
		ret |= znp_nv_set(net->nv, znp_nv_osal(ZB_NV_TCLK_SEED), seed, sizeof(seed));
	}
	/* The NWK frame counter of this network starts at 0. */
	memset(secmat, 0, sizeof(secmat));
	memcpy(&secmat[4], epid, 8);
	ret |= znp_nv_set(net->nv, zbn_exkey(ZB_NVEX_NWK_SEC_MATERIAL, 0), secmat, sizeof(secmat));
	forget_children(net);
	ret |= znp_nv_set(net->nv, znp_nv_osal(ZB_NV_BDB_NODE_IS_ON_NETWORK), &on_network, 1);
	ret |= znp_nv_flush(net->nv);
	return ret != 0 ? -EIO : 0;
}

/* Form a new network: scan, choose channel, PAN and keys, store them, start the MAC. */
static int form_new(struct zb_net *net)
{
	uint32_t mask = net->bdb_primary != 0U ? net->bdb_primary : net->bdb_secondary;
	uint8_t nib[ZB_NIB_LEN], key[ZB_KEYDESC_LEN], epid[8];
	size_t beacon_count = 0;
	uint8_t picked_channel;
	uint16_t pan;
	int ret;

	mask &= ZB_ALL_CHANNELS;
	if (mask == 0U) {
		mask = ZB_ALL_CHANNELS;
	}
	ret = scan_pick_channel(net, mask, &picked_channel, &beacon_count);
	if (ret != 0) {
		return ret;
	}
	pan = choose_pan_id(net, picked_channel, beacon_count);
	choose_extended_pan_id(net, epid);
	ret = choose_network_key(net, key);
	if (ret != 0) {
		return ret;
	}
	nib_build(nib, net, picked_channel, pan, epid, BIT(picked_channel));
	ret = store_network(net, nib, key, epid);
	if (ret != 0) {
		return ret;
	}

	memcpy(net->epid, epid, 8);
	net->pan = pan;
	net->channel = picked_channel;
	net->upd = 0;
	return start_mac(net);
}

static int bdb_job(struct zb_mac *mac, void *arg)
{
	struct zb_net *net = arg;
	uint8_t mode = net->job.mode;
	bool restored = net->formed;
	int ret = 0;

	ARG_UNUSED(mac);
	if ((mode & ZB_BDB_FORMATION) != 0U) {
		report_bdb(net, ZB_BDB_IN_PROGRESS, ZB_BDB_FORMATION, BDB_NOTIFY_REMAINING);
		if (!restored) {
			set_state(net, ZB_DEV_COORD_STARTING);
			/* A stored network is brought up, never overwritten by a new one. */
			if (load_network(net)) {
				ret = start_mac(net);
				restored = ret == 0;
			} else {
				ret = form_new(net);
			}
		}
		if (ret == 0) {
			set_state(net, ZB_DEV_COORD);
			/* Z-Stack answers FormationFailure when the network already existed. */
			report_bdb(net, restored ? ZB_BDB_FORMATION_FAILURE : ZB_BDB_SUCCESS,
				   ZB_BDB_FORMATION, 0);
		} else {
			set_state(net, ZB_DEV_HOLD);
			report_bdb(net, ZB_BDB_FORMATION_FAILURE, ZB_BDB_FORMATION, 0);
		}
	}
	if ((mode & ZB_BDB_STEERING) != 0U) {
		if (net->formed) {
			(void)zb_net_permit(net, STEERING_SECONDS);
			report_bdb(net, ZB_BDB_SUCCESS, ZB_BDB_STEERING, 0);
		} else {
			report_bdb(net, 2 /* NoNetwork */, ZB_BDB_STEERING, 0);
		}
	}
	net->job.busy = false;
	return 0;
}

void zb_net_bdb_set_channel(struct zb_net *net, bool primary, uint32_t mask)
{
	if (primary) {
		net->bdb_primary = mask;
	} else {
		net->bdb_secondary = mask;
	}
}

int zb_net_bdb_start(struct zb_net *net, uint8_t mode)
{
	if (net->job.busy) {
		return -EBUSY;
	}
	net->job.busy = true;
	net->job.mode = mode;
	if (zb_mac_post(net->mac, bdb_job, net) != 0) {
		net->job.busy = false;
		return -EBUSY;
	}
	return 0;
}

int zb_net_permit(struct zb_net *net, uint8_t seconds)
{
	int ret = zb_mac_permit(net->mac, seconds);

	if (ret == 0 && net->cb.permit != NULL) {
		net->cb.permit(net->cb.ctx, seconds);
	}
	return ret;
}

static int discover_job(struct zb_mac *mac, void *arg)
{
	struct zb_net *net = arg;
	size_t beacon_count = 0;
	int ret = zb_mac_active_scan(mac, net->job.mask, net->job.exp, net->job.beacons,
				   ARRAY_SIZE(net->job.beacons), &beacon_count);

	for (size_t i = 0; i < beacon_count && net->cb.beacons != NULL; i += BEACONS_PER_AREQ) {
		net->cb.beacons(net->cb.ctx, &net->job.beacons[i], MIN((size_t)BEACONS_PER_AREQ, beacon_count - i));
	}
	if (net->cb.discovery_done != NULL) {
		net->cb.discovery_done(net->cb.ctx, ret == 0 ? 0 : 1);
	}
	net->job.busy = false;
	return 0;
}

int zb_net_discover(struct zb_net *net, uint32_t mask, uint8_t exp)
{
	if (exp > ZB_MAC_SCAN_EXP_MAX) {
		return -EINVAL;
	}
	if (net->job.busy) {
		return -EBUSY;
	}
	net->job.busy = true;
	net->job.mask = mask & ZB_ALL_CHANNELS;
	net->job.exp = exp;
	if (zb_mac_post(net->mac, discover_job, net) != 0) {
		net->job.busy = false;
		return -EBUSY;
	}
	return 0;
}

static int energy_job(struct zb_mac *mac, void *arg)
{
	struct zb_net *net = arg;
	int ret = zb_mac_energy_scan(mac, net->job.mask, net->job.exp, net->job.ed);

	if (net->cb.energy_done != NULL) {
		net->cb.energy_done(net->cb.ctx, ret, net->job.mask, net->job.ed,
				  (size_t)popcount_mask(net->job.mask), net->job.tag);
	}
	net->job.busy = false;
	return 0;
}

int zb_net_energy_scan(struct zb_net *net, uint32_t mask, uint8_t exp, uint32_t tag)
{
	mask &= ZB_ALL_CHANNELS;
	if (mask == 0U || exp > ZB_MAC_SCAN_EXP_MAX) {
		return -EINVAL;
	}
	if (net->job.busy) {
		return -EBUSY;
	}
	net->job.busy = true;
	net->job.mask = mask;
	net->job.exp = exp;
	net->job.tag = tag;
	if (zb_mac_post(net->mac, energy_job, net) != 0) {
		net->job.busy = false;
		return -EBUSY;
	}
	return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Channel change and the association table, for the host */

int zb_net_change_channel(struct zb_net *net, uint8_t channel)
{
	uint8_t upd;
	uint8_t mask[4];

	if (channel < 11U || channel > 26U) {
		return -EINVAL;
	}
	if (!net->formed) {
		return -ENOTCONN;
	}
	upd = (uint8_t)(net->upd + 1U);
	mt_put_u32(mask, BIT(channel));
	/* NV first (the NIB is the source of truth), then the radio. */
	if (znp_nv_write(net->nv, znp_nv_osal(ZB_NV_NIB), ZB_NIB_CHANNEL, &channel, 1) != 0 ||
	    znp_nv_write(net->nv, znp_nv_osal(ZB_NV_NIB), ZB_NIB_CHANNEL_LIST, mask, 4) != 0 ||
	    znp_nv_write(net->nv, znp_nv_osal(ZB_NV_NIB), ZB_NIB_UPDATE_ID, &upd, 1) != 0 ||
	    znp_nv_flush(net->nv) != 0) {
		return -EIO;
	}
	net->channel = channel;
	net->upd = upd;
	return start_mac(net);
}

int zb_net_set_channel_mask(struct zb_net *net, uint32_t mask, uint16_t manager)
{
	uint8_t mask_bytes[4], manager_bytes[2];

	if ((mask & ~ZB_ALL_CHANNELS) != 0U) {
		return -EINVAL;
	}
	if (!net->formed) {
		return -ENOTCONN;
	}
	mt_put_u32(mask_bytes, mask);
	mt_put_u16(manager_bytes, manager);
	if (znp_nv_write(net->nv, znp_nv_osal(ZB_NV_NIB), ZB_NIB_CHANNEL_LIST, mask_bytes, 4) != 0 ||
	    znp_nv_write(net->nv, znp_nv_osal(ZB_NV_NIB), ZB_NIB_MANAGER_ADDR, manager_bytes, 2) != 0) {
		return -EIO;
	}
	return 0;
}

int zb_net_child_add(struct zb_net *net, uint16_t nwk, const uint8_t ext[8], uint8_t cap)
{
	struct zb_child *child;
	int i;

	k_mutex_lock(&net->lock, K_FOREVER);
	child = zbn_child_by_ext(net, ext);
	i = child != NULL ? (int)(child - net->children) : free_slot(net);
	if (i >= 0) {
		net->children[i] = (struct zb_child){.used = true, .nwk = nwk, .cap = cap};
		memcpy(net->children[i].ext, ext, 8);
		zbn_child_persist(net, i);
		update_capacity(net);
	}
	k_mutex_unlock(&net->lock);
	return i;
}

int zb_net_child_remove(struct zb_net *net, const uint8_t ext[8])
{
	struct zb_child *child;
	int i = -1;

	k_mutex_lock(&net->lock, K_FOREVER);
	child = zbn_child_by_ext(net, ext);
	if (child != NULL) {
		i = (int)(child - net->children);
		memset(child, 0, sizeof(*child));
		zbn_child_persist(net, i);
		update_capacity(net);
	}
	k_mutex_unlock(&net->lock);
	return i;
}
