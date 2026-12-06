/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * MT handlers of the Zigbee stack: APP_CNF (BDB commissioning), ZDO (the coordinator's own
 * descriptors, scans, permit join), AF (endpoint registry) and DEBUG. Layouts follow
 * zigpy-znp and zigbee-herdsman.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>

#include <zigbee/zb_stack.h>

enum {
	ZDO_NWK_ADDR_REQ = 0x00,
	ZDO_IEEE_ADDR_REQ = 0x01,
	ZDO_NODE_DESC_REQ = 0x02,
	ZDO_POWER_DESC_REQ = 0x03,
	ZDO_SIMPLE_DESC_REQ = 0x04,
	ZDO_ACTIVE_EP_REQ = 0x05,
	ZDO_MATCH_DESC_REQ = 0x06,
	ZDO_NWK_DISCOVERY_REQ = 0x26,
	ZDO_MGMT_LQI_REQ = 0x31,
	ZDO_MGMT_RTG_REQ = 0x32,
	ZDO_MGMT_BIND_REQ = 0x33,
	ZDO_MGMT_LEAVE_REQ = 0x34,
	ZDO_MGMT_PERMIT_JOIN_REQ = 0x36,
	ZDO_MGMT_NWK_UPDATE_REQ = 0x37,
	ZDO_MSG_CB_REGISTER = 0x3E,
	ZDO_STARTUP_FROM_APP = 0x40,
	ZDO_EXT_FIND_GROUP = 0x4A,
	ZDO_EXT_ADD_GROUP = 0x4B,
	ZDO_EXT_ROUTE_DISC = 0x45,
	ZDO_EXT_ROUTE_CHK = 0x46,
	ZDO_EXT_NWK_INFO = 0x50,

	ZDO_NODE_DESC_RSP = 0x82,
	ZDO_SIMPLE_DESC_RSP = 0x84,
	ZDO_ACTIVE_EP_RSP = 0x85,
	ZDO_MGMT_PERMIT_JOIN_RSP = 0xB6,
	ZDO_MGMT_NWK_UPDATE_NOTIFY = 0xB8,
	ZDO_STATE_CHANGE_IND = 0xC0,
	ZDO_BEACON_NOTIFY_IND = 0xC5,
	ZDO_NWK_DISCOVERY_CNF = 0xC7,
	ZDO_PERMIT_JOIN_IND = 0xCB,
	ZDO_TC_DEV_IND = 0xCA,
	ZDO_END_DEVICE_ANNCE_IND = 0xC1,
	ZDO_MSG_CB_INCOMING = 0xFF,
};

enum {
	AF_REGISTER = 0x00,
	AF_DATA_REQUEST = 0x01,
	AF_DATA_REQUEST_EXT = 0x02,
	AF_DATA_CONFIRM = 0x80,
	AF_INCOMING_MSG = 0x81,
};

enum {
	APP_CNF_BDB_START_COMMISSIONING = 0x05,
	APP_CNF_BDB_SET_CHANNEL = 0x08,
	APP_CNF_BDB_COMMISSIONING_NOTIFICATION = 0x80,
};

/* ZDO cluster ids of the requests the coordinator answers about itself. */
enum {
	ZCL_NWK_ADDR_REQ = 0x0000,
	ZCL_IEEE_ADDR_REQ = 0x0001,
	ZCL_NODE_DESC_REQ = 0x0002,
	ZCL_POWER_DESC_REQ = 0x0003,
	ZCL_SIMPLE_DESC_REQ = 0x0004,
	ZCL_ACTIVE_EP_REQ = 0x0005,
	ZCL_MATCH_DESC_REQ = 0x0006,
	ZCL_MGMT_LQI_REQ = 0x0031,
	ZCL_MGMT_RTG_REQ = 0x0032,
	ZCL_MGMT_BIND_REQ = 0x0033,
	ZCL_MGMT_LEAVE_REQ = 0x0034,
	ZCL_MGMT_PERMIT_JOIN_REQ = 0x0036,
	ZCL_MGMT_NWK_UPDATE_REQ = 0x0038,
	ZCL_DEVICE_ANNCE = 0x0013,
	ZCL_RSP_BIT = 0x8000,
	ZCL_NWK_ADDR_RSP = 0x8000,
	ZCL_IEEE_ADDR_RSP = 0x8001,
};

/* Scan duration values of Mgmt_NWK_Update_req that are no scan. */
#define NWK_UPDATE_CHANNEL_CHANGE 0xFE
#define NWK_UPDATE_SET_MASK       0xFF
#define NWK_UPDATE_SCAN_MAX       5

/* AF/ZDO status bytes. */
#define STATUS_OK            0x00
#define STATUS_FAIL          0x01
#define STATUS_INVALID_PARAM 0x02
#define STATUS_BUFFER_FULL   0x11
#define ZDO_INVALID_EP       0x82
#define ZDO_NOT_SUPPORTED    0x84
#define AF_NWK_NO_ROUTE      0xCD
#define ROUTING_NO_ENTRY     4

#define NWK_COORDINATOR 0x0000

/* AF_DATA_REQUEST_EXT address modes and options. */
#define AF_ADDR_NWK            0x02
#define AF_ADDR_BROADCAST      0x0F
#define AF_OPTION_ACK_REQUEST  0x10
#define NWK_BROADCAST_ROUTERS 0xFFFC

#define DEVICE_TYPE_COORDINATOR 1

static struct zb_stack *stk(struct znp *znp)
{
	return znp->stack;
}

static int status_rsp(struct mt_frame *rsp, uint8_t status)
{
	rsp->data[0] = status;
	rsp->len = 1;
	return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Descriptors of the coordinator itself */

#define NODE_DESC_LEN 13

/* Logical type coordinator, 2.4 GHz, FFD on mains with receiver on, TI manufacturer code. */
static void node_desc(uint8_t dest[NODE_DESC_LEN])
{
	static const uint8_t desc[NODE_DESC_LEN] = {
		0x00,       /* logical type 0 (coordinator), no complex/user descriptor */
		0x40,       /* APS flags 0, frequency band: 2.4 GHz */
		0x8F,       /* MAC capability: alt coordinator, FFD, mains, rx on idle, allocate */
		0x35, 0x11, /* manufacturer code 0x1135 */
		0x52,       /* maximum buffer size */
		0x52, 0x00, /* maximum incoming transfer size */
		0x00, 0x2C, /* server mask: stack compliance revision 22 */
		0x52, 0x00, /* maximum outgoing transfer size */
		0x00,       /* descriptor capability */
	};

	memcpy(dest, desc, sizeof(desc));
}

/* Active endpoint list body: status, nwk, count, endpoints. Returns the length. */
static size_t body_active_ep(struct zb_stack *stack, uint8_t *out)
{
	uint8_t count = 0;

	out[0] = STATUS_OK;
	mt_put_u16(&out[1], NWK_COORDINATOR);
	for (int i = 0; i < ZB_EP_MAX; i++) {
		if (stack->eps[i].used) {
			out[4 + count++] = stack->eps[i].ep;
		}
	}
	out[3] = count;
	return 4U + count;
}

static size_t body_node_desc(uint8_t *out)
{
	out[0] = STATUS_OK;
	mt_put_u16(&out[1], NWK_COORDINATOR);
	node_desc(&out[3]);
	return 3U + NODE_DESC_LEN;
}

static size_t body_simple_desc(struct zb_stack *stack, uint8_t endpoint_id, uint8_t *out)
{
	const struct zb_ep *endpoint = NULL;
	size_t offset;

	for (int i = 0; i < ZB_EP_MAX; i++) {
		if (stack->eps[i].used && stack->eps[i].ep == endpoint_id) {
			endpoint = &stack->eps[i];
		}
	}
	mt_put_u16(&out[1], NWK_COORDINATOR);
	if (endpoint == NULL) {
		out[0] = ZDO_INVALID_EP;
		out[3] = 0;
		return 4;
	}
	out[0] = STATUS_OK;
	offset = 4;
	out[offset++] = endpoint->ep;
	mt_put_u16(&out[offset], endpoint->profile);
	mt_put_u16(&out[offset + 2], endpoint->device);
	offset += 4;
	out[offset++] = endpoint->version & 0x0F;
	out[offset++] = endpoint->nin;
	for (int i = 0; i < endpoint->nin; i++, offset += 2) {
		mt_put_u16(&out[offset], endpoint->in[i]);
	}
	out[offset++] = endpoint->nout;
	for (int i = 0; i < endpoint->nout; i++, offset += 2) {
		mt_put_u16(&out[offset], endpoint->out[i]);
	}
	out[3] = (uint8_t)(offset - 4);
	return offset;
}

static size_t body_energy(int status, uint32_t mask, const uint8_t *energies, size_t count, uint8_t *out)
{
	out[0] = status == 0 ? STATUS_OK : STATUS_FAIL;
	mt_put_u32(&out[1], mask);
	mt_put_u16(&out[5], 0); /* total transmissions */
	mt_put_u16(&out[7], 0); /* transmission failures */
	out[9] = (uint8_t)count;
	memcpy(&out[10], energies, count);
	return 10U + count;
}

/* A ZDO message as the host's message callback sees it (@p cluster as on air). */
static void msg_cb_incoming(struct zb_stack *stack, uint16_t src, bool bcast, uint16_t cluster,
			    uint8_t tsn, const uint8_t *body, size_t len, bool after)
{
	uint8_t data[9 + 100];

	if (len > 100U) {
		return;
	}
	mt_put_u16(&data[0], src);
	data[2] = bcast ? 1 : 0;
	mt_put_u16(&data[3], cluster);
	data[5] = 0; /* security use */
	data[6] = tsn;
	mt_put_u16(&data[7], NWK_COORDINATOR);
	memcpy(&data[9], body, len);
	if (after) {
		znp_send_areq_after(stack->znp, MT_ZDO, ZDO_MSG_CB_INCOMING, data, (uint8_t)(9U + len));
	} else {
		znp_send_areq(stack->znp, MT_ZDO, ZDO_MSG_CB_INCOMING, data, (uint8_t)(9U + len));
	}
}

/* ------------------------------------------------------------------------------------------ */
/* Events from the net layer, to the host */

static void ev_state(void *ctx, uint8_t state)
{
	struct zb_stack *stack = ctx;

	znp_send_areq(stack->znp, MT_ZDO, ZDO_STATE_CHANGE_IND, &state, 1);
}

static void ev_bdb(void *ctx, uint8_t status, uint8_t mode, uint8_t remaining)
{
	struct zb_stack *stack = ctx;
	const uint8_t data[] = {status, mode, remaining};

	znp_send_areq(stack->znp, MT_APP_CNF, APP_CNF_BDB_COMMISSIONING_NOTIFICATION, data, sizeof(data));
}

static void ev_beacons(void *ctx, const struct zb_beacon_info *beacon, size_t count)
{
	struct zb_stack *stack = ctx;
	uint8_t data[1 + 8 * 21];
	uint8_t *cursor = &data[1];

	data[0] = (uint8_t)count;
	for (size_t i = 0; i < count; i++, cursor += 21) {
		mt_put_u16(&cursor[0], beacon[i].src_short);
		mt_put_u16(&cursor[2], beacon[i].pan);
		cursor[4] = beacon[i].channel;
		cursor[5] = beacon[i].permit ? 1 : 0;
		cursor[6] = beacon[i].router_cap ? 1 : 0;
		cursor[7] = beacon[i].ed_cap ? 1 : 0;
		cursor[8] = beacon[i].proto_ver;
		cursor[9] = beacon[i].stack_profile;
		cursor[10] = beacon[i].lqi;
		cursor[11] = beacon[i].depth;
		cursor[12] = beacon[i].upd;
		memcpy(&cursor[13], beacon[i].epid, 8);
	}
	znp_send_areq(stack->znp, MT_ZDO, ZDO_BEACON_NOTIFY_IND, data, (uint8_t)(1U + 21U * count));
}

static void ev_discovery_done(void *ctx, uint8_t status)
{
	struct zb_stack *stack = ctx;

	znp_send_areq(stack->znp, MT_ZDO, ZDO_NWK_DISCOVERY_CNF, &status, 1);
}

/* The tag of an energy scan: a ZDO response through the message callback, or the MT AREQ. */
#define ESCAN_TAG_LOOPBACK BIT(8)

static void ev_energy_done(void *ctx, int status, uint32_t mask, const uint8_t *energies, size_t count,
			   uint32_t tag)
{
	struct zb_stack *stack = ctx;
	uint8_t body[10 + 16];
	size_t len = body_energy(status, mask, energies, count, body);

	if ((tag & ESCAN_TAG_LOOPBACK) != 0U) {
		msg_cb_incoming(stack, NWK_COORDINATOR, false, ZCL_MGMT_NWK_UPDATE_REQ | ZCL_RSP_BIT,
				(uint8_t)tag, body, len, false);
	} else {
		uint8_t data[2 + 10 + 16];

		mt_put_u16(data, NWK_COORDINATOR);
		memcpy(&data[2], body, len);
		znp_send_areq(stack->znp, MT_ZDO, ZDO_MGMT_NWK_UPDATE_NOTIFY, data, (uint8_t)(2U + len));
	}
}

static void ev_permit(void *ctx, uint8_t duration)
{
	struct zb_stack *stack = ctx;

	znp_send_areq(stack->znp, MT_ZDO, ZDO_PERMIT_JOIN_IND, &duration, 1);
}

static void ev_tc_join(void *ctx, uint16_t nwk, const uint8_t ext[8], uint16_t parent)
{
	struct zb_stack *stack = ctx;
	uint8_t data[12];

	mt_put_u16(data, nwk);
	memcpy(&data[2], ext, 8);
	mt_put_u16(&data[10], parent);
	znp_send_areq_after(stack->znp, MT_ZDO, ZDO_TC_DEV_IND, data, sizeof(data));
}

static void ev_data_confirm(void *ctx, uint8_t status, uint32_t tag)
{
	struct zb_stack *stack = ctx;
	uint8_t data[3] = {status};

	sys_put_be16((uint16_t)tag, &data[1]);
	znp_send_areq_after(stack->znp, MT_AF, AF_DATA_CONFIRM, data, sizeof(data));
}

/* A ZDO frame from a device: responses and the device announcement, in the host's style. */
static void zdo_incoming(struct zb_stack *stack, const struct zb_aps_rx *received)
{
	const uint8_t *body = &received->data[1];
	size_t len = received->len - 1U;
	uint8_t tsn = received->data[0];
	uint8_t data[2 + 100];

	if (received->len < 1U) {
		return;
	}
	if (received->cluster == ZCL_DEVICE_ANNCE && len >= 11U) {
		/* srcaddr, nwkaddr, IEEE address, capabilities */
		mt_put_u16(data, received->src);
		memcpy(&data[2], body, 11);
		znp_send_areq_after(stack->znp, MT_ZDO, ZDO_END_DEVICE_ANNCE_IND, data, 13);
	}
	if (stack->msg_cb) {
		msg_cb_incoming(stack, received->src, received->broadcast, received->cluster, tsn, body, len, true);
		return;
	}
	if ((received->cluster & ZCL_RSP_BIT) == 0U || len > 98U) {
		return;
	}
	if (received->cluster == ZCL_NWK_ADDR_RSP || received->cluster == ZCL_IEEE_ADDR_RSP) {
		/* No source address; Z-Stack puts the start index before the count. */
		memcpy(data, body, len);
		if (len >= 13U) {
			uint8_t swap = data[11];

			data[11] = data[12];
			data[12] = swap;
		} else if (len == 11U) {
			data[11] = 0;
			data[12] = 0;
			len = 13;
		}
		znp_send_areq_after(stack->znp, MT_ZDO, (uint8_t)(0x80U + (received->cluster & 0xFFU)), data, (uint8_t)len);
		return;
	}
	mt_put_u16(data, received->src);
	memcpy(&data[2], body, len);
	znp_send_areq_after(stack->znp, MT_ZDO, (uint8_t)(0x80U + (received->cluster & 0xFFU)), data, (uint8_t)(2U + len));
}

/* An application frame: AF_INCOMING_MSG. */
static void af_incoming(struct zb_stack *stack, const struct zb_aps_rx *received)
{
	uint8_t data[17 + ZB_APS_MAX_PAYLOAD];

	mt_put_u16(&data[0], 0); /* group */
	mt_put_u16(&data[2], received->cluster);
	mt_put_u16(&data[4], received->src);
	data[6] = received->src_ep;
	data[7] = received->dst_ep;
	data[8] = received->broadcast ? 1 : 0;
	data[9] = received->lqi;
	data[10] = 0; /* security use */
	mt_put_u32(&data[11], (uint32_t)k_uptime_get());
	data[15] = received->aps_counter;
	data[16] = received->len;
	memcpy(&data[17], received->data, received->len);
	znp_send_areq_after(stack->znp, MT_AF, AF_INCOMING_MSG, data, (uint8_t)(17U + received->len));
}

static void ev_aps_rx(void *ctx, const struct zb_aps_rx *received)
{
	struct zb_stack *stack = ctx;

	if (received->dst_ep == 0U && received->profile == 0U) {
		zdo_incoming(stack, received);
	} else {
		af_incoming(stack, received);
	}
}

static void ev_trace(void *ctx, const char *msg)
{
	zb_stack_trace(ctx, 1, "%s", msg);
}

const struct zb_net_cb zb_stack_net_cb = {
	.trace = ev_trace,
	.tc_join = ev_tc_join,
	.aps_rx = ev_aps_rx,
	.data_confirm = ev_data_confirm,
	.state = ev_state,
	.bdb = ev_bdb,
	.beacons = ev_beacons,
	.discovery_done = ev_discovery_done,
	.energy_done = ev_energy_done,
	.permit = ev_permit,
};

/* ------------------------------------------------------------------------------------------ */
/* APP_CNF */

int znp_appcnf_handler(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	struct zb_stack *stack = stk(znp);

	switch (req->cmd) {
	case APP_CNF_BDB_SET_CHANNEL:
		if (req->len != 5U) {
			return MT_ERR_LENGTH;
		}
		zb_net_bdb_set_channel(&stack->net, req->data[0] != 0U, mt_get_u32(&req->data[1]));
		return status_rsp(rsp, STATUS_OK);
	case APP_CNF_BDB_START_COMMISSIONING:
		if (req->len != 1U) {
			return MT_ERR_LENGTH;
		}
		return status_rsp(rsp, zb_net_bdb_start(&stack->net, req->data[0]) == 0 ? STATUS_OK
										      : STATUS_FAIL);
	}
	return MT_ERR_COMMAND;
}

/* ------------------------------------------------------------------------------------------ */
/* DEBUG */

int znp_debug_handler(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	if (req->cmd == 0x00) { /* DEBUG_SET_THRESHOLD: component, threshold */
		if (req->len != 2U) {
			return MT_ERR_LENGTH;
		}
		stk(znp)->trace_level = req->data[1];
		return status_rsp(rsp, STATUS_OK);
	}
	return MT_ERR_COMMAND;
}

/* ------------------------------------------------------------------------------------------ */
/* ZDO */

/* The ZDO request is meant for this device (or everyone). */
static bool for_me(uint16_t dst)
{
	return dst == NWK_COORDINATOR || dst == 0xFFFF || dst == 0xFFFD || dst == NWK_BROADCAST_ROUTERS;
}

static void permit_from_zdo(struct zb_stack *stack, uint8_t duration)
{
	(void)zb_net_permit(&stack->net, duration);
}

/* Both address responses carry this: status, IEEE address, short address of the coordinator. */
static size_t body_addr(struct zb_stack *stack, bool is_mt, uint8_t reqtype, uint8_t start, uint8_t *out)
{
	size_t offset = 0;
	uint8_t list[16], count = 0;

	out[offset++] = STATUS_OK;
	memcpy(&out[offset], zb_net_eui(&stack->net), 8);
	offset += 8;
	mt_put_u16(&out[offset], NWK_COORDINATOR);
	offset += 2;
	if (reqtype == 1U) {
		/* Extended request: the children, from the start index. */
		uint8_t k = 0;

		for (int i = 0; i < ZB_NET_MAX_CHILDREN && count < sizeof(list) / 2U; i++) {
			if (stack->net.children[i].used && !stack->net.children[i].tentative && k++ >= start) {
				mt_put_u16(&list[2U * count++], stack->net.children[i].nwk);
			}
		}
	}
	if (is_mt) {
		/* Z-Stack's MT order: start index before the count. */
		out[offset++] = start;
		out[offset++] = count;
	} else if (reqtype == 1U) {
		out[offset++] = count;
		out[offset++] = start;
	}
	memcpy(&out[offset], list, 2U * count);
	return offset + 2U * count;
}

/* True when a requested 16 bit cluster id (little endian list) is one the endpoint lists. */
static bool lists_share_cluster(const uint8_t *requested, int requested_count, const uint16_t *served,
				int served_count)
{
	for (int requested_index = 0; requested_index < requested_count; requested_index++) {
		for (int served_index = 0; served_index < served_count; served_index++) {
			if (mt_get_u16(&requested[2 * requested_index]) == served[served_index]) {
				return true;
			}
		}
	}
	return false;
}

/*
 * A match is a cluster the endpoint serves that the requester lists as input or one it uses that
 * the requester lists as output.
 */
static bool endpoint_matches(const struct zb_ep *endpoint, const uint8_t *in_clusters, int in_count,
			     const uint8_t *out_clusters, int out_count)
{
	return lists_share_cluster(in_clusters, in_count, endpoint->in, endpoint->nin) ||
	       lists_share_cluster(out_clusters, out_count, endpoint->out, endpoint->nout);
}

/* Match descriptor request: short address, profile, input clusters, output clusters. */
static size_t body_match_desc(struct zb_stack *stack, const uint8_t *payload, size_t len, bool unicast,
			      uint8_t *out)
{
	uint16_t profile;
	uint8_t in_count, out_count, found = 0;
	const uint8_t *in_clusters, *out_clusters;

	if (len < 6U) {
		return 0;
	}
	profile = mt_get_u16(&payload[2]);
	in_count = payload[4];
	if (len < 5U + 2U * in_count + 1U) {
		return 0;
	}
	in_clusters = &payload[5];
	out_count = payload[5U + 2U * in_count];
	if (len < 6U + 2U * in_count + 2U * out_count) {
		return 0;
	}
	out_clusters = &payload[6U + 2U * in_count];
	out[0] = STATUS_OK;
	mt_put_u16(&out[1], NWK_COORDINATOR);
	for (int i = 0; i < ZB_EP_MAX && found < 16U; i++) {
		const struct zb_ep *endpoint = &stack->eps[i];

		if (!endpoint->used || (profile != 0xFFFFU && profile != endpoint->profile)) {
			continue;
		}
		if (endpoint_matches(endpoint, in_clusters, in_count, out_clusters, out_count)) {
			out[4U + found++] = endpoint->ep;
		}
	}
	out[3] = found;
	return found == 0U && !unicast ? 0U : 4U + found;
}

/*
 * The body of the response to a ZDO request about this device, @p p the request payload
 * (after the transaction number). Returns its length; 0 when no response is due (a broadcast
 * that does not concern this device).
 */
static size_t zdo_body(struct zb_stack *stack, uint16_t cluster, const uint8_t *payload, size_t len,
		       bool unicast, bool is_mt, uint8_t *out)
{
	switch (cluster) {
	case ZCL_NWK_ADDR_REQ: /* IEEE address, request type, start index */
		if (len < 10U || memcmp(payload, zb_net_eui(&stack->net), 8) != 0) {
			return 0;
		}
		return body_addr(stack, is_mt, payload[8], payload[9], out);
	case ZCL_IEEE_ADDR_REQ: /* short address, request type, start index */
		if (len < 4U || mt_get_u16(payload) != NWK_COORDINATOR) {
			return 0;
		}
		return body_addr(stack, is_mt, payload[2], payload[3], out);
	case ZCL_NODE_DESC_REQ:
		return body_node_desc(out);
	case ZCL_POWER_DESC_REQ:
		out[0] = STATUS_OK;
		mt_put_u16(&out[1], NWK_COORDINATOR);
		out[3] = 0x10; /* receiver on when idle, mains available */
		out[4] = 0xC1; /* mains, full level */
		return 5;
	case ZCL_ACTIVE_EP_REQ:
		return body_active_ep(stack, out);
	case ZCL_SIMPLE_DESC_REQ:
		return len >= 3U ? body_simple_desc(stack, payload[2], out) : 0U;
	case ZCL_MATCH_DESC_REQ:
		return body_match_desc(stack, payload, len, unicast, out);
	case ZCL_MGMT_LQI_REQ:
	case ZCL_MGMT_RTG_REQ:
	case ZCL_MGMT_BIND_REQ:
		/* Tables with no entries yet: status, total, start index, count. */
		if (len < 1U) {
			return 0;
		}
		out[0] = STATUS_OK;
		out[1] = 0;
		out[2] = payload[0];
		out[3] = 0;
		return 4;
	default:
		/* A request this firmware does not serve: say so rather than leave the host waiting. */
		if (!unicast || (cluster & ZCL_RSP_BIT) != 0U) {
			return 0;
		}
		out[0] = ZDO_NOT_SUPPORTED;
		mt_put_u16(&out[1], NWK_COORDINATOR);
		return 3;
	}
}

/* The AREQ that carries a ZDO response when ZDO_DIRECT_CB is on (0x80 + the cluster's low byte). */
static void zdo_areq_rsp(struct zb_stack *stack, uint16_t cluster, const uint8_t *body, size_t len)
{
	uint8_t data[2 + 64];
	size_t skip = cluster == ZCL_NWK_ADDR_REQ || cluster == ZCL_IEEE_ADDR_REQ ? 0U : 2U;

	/* Everything but the two address responses starts with the source address. */
	mt_put_u16(data, NWK_COORDINATOR);
	memcpy(&data[skip], body, len);
	znp_send_areq_after(stack->znp, MT_ZDO, (uint8_t)(0x80U + (cluster & 0xFFU)), data, (uint8_t)(skip + len));
}

/* A ZDO request to another device (or a broadcast): [TSN][payload] as an APS frame to endpoint 0. */
static int zdo_send(struct zb_stack *stack, uint16_t dst, uint16_t cluster, const uint8_t *payload,
		    size_t len)
{
	uint8_t data[ZB_APS_MAX_PAYLOAD];
	struct zb_aps_tx aps_tx = {
		.dst = dst,
		.broadcast = dst >= NWK_BROADCAST_ROUTERS,
		.cluster = cluster,
		.data = data,
		.len = 1U + len,
	};

	if (len + 1U > sizeof(data)) {
		return -EMSGSIZE;
	}
	data[0] = stack->zdo_tsn++;
	memcpy(&data[1], payload, len);
	return zb_net_send(&stack->net, &aps_tx);
}

static int send_status(struct mt_frame *rsp, int result)
{
	return status_rsp(rsp, result == 0 ? STATUS_OK : result == -EMSGSIZE ? STATUS_INVALID_PARAM : STATUS_FAIL);
}

/*
 * A ZDO request over MT: the payload is the destination, then the ZDO request without its TSN.
 * About this device it is answered here, otherwise it goes over the air.
 */
static int zdo_mt_request(struct zb_stack *stack, uint16_t cluster, const uint8_t *data, size_t len,
			  struct mt_frame *rsp)
{
	/* Requests about a device: the short address of interest follows the destination. */
	bool about_device = cluster >= ZCL_NODE_DESC_REQ && cluster <= ZCL_MATCH_DESC_REQ;
	uint8_t body[64];
	uint16_t dst;
	size_t body_len;

	if (len < 2U) {
		return MT_ERR_LENGTH;
	}
	dst = mt_get_u16(data);
	if (for_me(dst) && (!about_device || len < 4U || mt_get_u16(&data[2]) == NWK_COORDINATOR)) {
		body_len = zdo_body(stack, cluster, data + 2, len - 2U, dst == NWK_COORDINATOR, true, body);
		if (body_len > 0U) {
			zdo_areq_rsp(stack, cluster, body, body_len);
		}
		return status_rsp(rsp, STATUS_OK);
	}
	return send_status(rsp, zdo_send(stack, dst, cluster, data + 2, len - 2U));
}

/* A ZDO request over MT whose payload must be exactly @p length bytes. */
static int zdo_request_exact(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp,
			     uint8_t length)
{
	if (req->len != length) {
		return MT_ERR_LENGTH;
	}
	return zdo_mt_request(stack, req->cmd, req->data, req->len, rsp);
}

static int zdo_request_at_least(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp,
				uint8_t length)
{
	if (req->len < length) {
		return MT_ERR_LENGTH;
	}
	return zdo_mt_request(stack, req->cmd, req->data, req->len, rsp);
}

/*
 * NWK_ADDR: IEEE address, request type, start index (broadcast to the network).
 * IEEE_ADDR: the short address first, answered by that device.
 */
static int zdo_address_request(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp)
{
	const uint8_t *data = req->data;
	uint8_t body[64];
	size_t body_len;

	if (req->len < 4U) {
		return MT_ERR_LENGTH;
	}
	body_len = zdo_body(stack, req->cmd, data, req->len, true, true, body);
	if (body_len > 0U) {
		zdo_areq_rsp(stack, req->cmd, body, body_len);
		return status_rsp(rsp, STATUS_OK);
	}
	return send_status(rsp, zdo_send(stack, req->cmd == ZDO_NWK_ADDR_REQ ? ZB_BCAST_RX_ON_IDLE
									 : mt_get_u16(data),
					 req->cmd, data, req->len));
}

static int zdo_nwk_discovery(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp)
{
	const uint8_t *data = req->data;

	if (req->len != 5U) {
		return MT_ERR_LENGTH;
	}
	if (data[4] > ZB_MAC_SCAN_EXP_MAX) {
		return status_rsp(rsp, STATUS_INVALID_PARAM);
	}
	return status_rsp(rsp, zb_net_discover(&stack->net, mt_get_u32(data), data[4]) == 0 ? STATUS_OK
											   : STATUS_FAIL);
}

/* address mode, destination, duration, TC significance */
static int zdo_mgmt_permit_join(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp)
{
	const uint8_t *data = req->data;
	uint8_t body[1];
	uint16_t dst;

	if (req->len != 5U) {
		return MT_ERR_LENGTH;
	}
	dst = mt_get_u16(&data[1]);
	if (for_me(dst)) {
		permit_from_zdo(stack, data[3]);
		body[0] = STATUS_OK;
		zdo_areq_rsp(stack, ZCL_MGMT_PERMIT_JOIN_REQ, body, 1);
	}
	if (dst == NWK_COORDINATOR) {
		return status_rsp(rsp, STATUS_OK);
	}
	/* Other devices and the routers around: the request goes over the air too. */
	return send_status(rsp, zdo_send(stack, dst, ZCL_MGMT_PERMIT_JOIN_REQ, &data[3], 2));
}

/* destination, address mode, channels, scan duration, scan count, manager */
static int zdo_mgmt_nwk_update(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp)
{
	const uint8_t *data = req->data;
	uint32_t mask;

	if (req->len != 11U) {
		return MT_ERR_LENGTH;
	}
	if (!for_me(mt_get_u16(data))) {
		return status_rsp(rsp, STATUS_FAIL);
	}
	mask = mt_get_u32(&data[3]);
	if (data[7] == NWK_UPDATE_CHANNEL_CHANGE) {
		if (__builtin_popcount(mask) != 1 || (mask & ~ZB_ALL_CHANNELS) != 0U) {
			return status_rsp(rsp, STATUS_INVALID_PARAM);
		}
		return status_rsp(rsp, zb_net_change_channel(&stack->net, (uint8_t)(__builtin_ctz(mask))) == 0
					       ? STATUS_OK
					       : STATUS_FAIL);
	}
	if (data[7] == NWK_UPDATE_SET_MASK) {
		return status_rsp(rsp, zb_net_set_channel_mask(&stack->net, mask, mt_get_u16(&data[9])) == 0
					       ? STATUS_OK
					       : STATUS_FAIL);
	}
	if (data[7] > NWK_UPDATE_SCAN_MAX) {
		return status_rsp(rsp, STATUS_INVALID_PARAM);
	}
	return status_rsp(rsp, zb_net_energy_scan(&stack->net, mask, data[7], 0) == 0 ? STATUS_OK : STATUS_FAIL);
}

/* Every ZDO response is delivered (ZDO_DIRECT_CB), whatever is registered. */
static int zdo_msg_cb_register(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp)
{
	if (req->len != 2U) {
		return MT_ERR_LENGTH;
	}
	stack->msg_cb = true;
	return status_rsp(rsp, STATUS_OK);
}

static int zdo_startup_from_app(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp)
{
	if (req->len != 2U) {
		return MT_ERR_LENGTH;
	}
	if (stack->net.formed) {
		znp_send_areq_after(stack->znp, MT_ZDO, ZDO_STATE_CHANGE_IND, (uint8_t[]){ZB_DEV_COORD}, 1);
		return status_rsp(rsp, 0); /* restored network state */
	}
	/* No network: form one as BDB would; reported as new network state. */
	return status_rsp(rsp, zb_net_bdb_start(&stack->net, ZB_BDB_FORMATION) == 0 ? 1 : 2);
}

/* Routes are found when the NWK layer exists: destination, options, radius. */
static int zdo_ext_route_disc(const struct mt_frame *req, struct mt_frame *rsp)
{
	if (req->len != 4U) {
		return MT_ERR_LENGTH;
	}
	return status_rsp(rsp, STATUS_OK);
}

/* destination, route status, options -> RoutingStatus */
static int zdo_ext_route_chk(const struct mt_frame *req, struct mt_frame *rsp)
{
	if (req->len != 4U) {
		return MT_ERR_LENGTH;
	}
	return status_rsp(rsp, ROUTING_NO_ENTRY);
}

static int zdo_ext_nwk_info(struct zb_stack *stack, struct mt_frame *rsp)
{
	mt_put_u16(&rsp->data[0], stack->net.formed ? NWK_COORDINATOR : 0xFFFE);
	rsp->data[2] = stack->net.dev_state;
	mt_put_u16(&rsp->data[3], stack->net.formed ? stack->net.pan : 0xFFFF);
	mt_put_u16(&rsp->data[5], NWK_COORDINATOR); /* parent: itself */
	memcpy(&rsp->data[7], stack->net.epid, 8);
	memcpy(&rsp->data[15], zb_net_eui(&stack->net), 8);
	rsp->data[23] = stack->net.formed ? stack->net.channel : 0;
	rsp->len = 24;
	return 0;
}

static int zdo_ext_find_group(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp)
{
	const uint8_t *data = req->data;
	struct zb_group *group = NULL;

	if (req->len != 3U) {
		return MT_ERR_LENGTH;
	}
	for (int i = 0; i < ZB_GROUP_MAX; i++) {
		if (stack->groups[i].used && stack->groups[i].ep == data[0] &&
		    stack->groups[i].id == mt_get_u16(&data[1])) {
			group = &stack->groups[i];
		}
	}
	rsp->data[0] = group != NULL ? STATUS_OK : STATUS_FAIL;
	mt_put_u16(&rsp->data[1], mt_get_u16(&data[1]));
	rsp->data[3] = group != NULL ? group->namelen : 0;
	if (group != NULL) {
		memcpy(&rsp->data[4], group->name, group->namelen);
	}
	rsp->len = (uint8_t)(4U + rsp->data[3]);
	return 0;
}

static int zdo_ext_add_group(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp)
{
	const uint8_t *data = req->data;

	if (req->len < 4U || data[3] > ZB_GROUP_NAME || req->len != 4U + data[3]) {
		return MT_ERR_LENGTH;
	}
	for (int i = 0; i < ZB_GROUP_MAX; i++) {
		if (!stack->groups[i].used) {
			stack->groups[i] = (struct zb_group){.used = true,
							     .ep = data[0],
							     .id = mt_get_u16(&data[1]),
							     .namelen = data[3]};
			memcpy(stack->groups[i].name, &data[4], data[3]);
			return status_rsp(rsp, STATUS_OK);
		}
	}
	return status_rsp(rsp, STATUS_FAIL);
}

int znp_zdo_handler(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	struct zb_stack *stack = stk(znp);

	switch (req->cmd) {
	case ZDO_NODE_DESC_REQ:
	case ZDO_POWER_DESC_REQ:
	case ZDO_ACTIVE_EP_REQ:
		/* destination, then the short address of interest */
		return zdo_request_exact(stack, req, rsp, 4);
	case ZDO_SIMPLE_DESC_REQ:
		return zdo_request_exact(stack, req, rsp, 5);
	case ZDO_MATCH_DESC_REQ:
	case ZDO_MGMT_LQI_REQ:
	case ZDO_MGMT_RTG_REQ:
	case ZDO_MGMT_BIND_REQ:
	case ZDO_MGMT_LEAVE_REQ:
		return zdo_request_at_least(stack, req, rsp, 3);
	case ZDO_NWK_ADDR_REQ:
	case ZDO_IEEE_ADDR_REQ:
		return zdo_address_request(stack, req, rsp);
	case ZDO_NWK_DISCOVERY_REQ:
		return zdo_nwk_discovery(stack, req, rsp);
	case ZDO_MGMT_PERMIT_JOIN_REQ:
		return zdo_mgmt_permit_join(stack, req, rsp);
	case ZDO_MGMT_NWK_UPDATE_REQ:
		return zdo_mgmt_nwk_update(stack, req, rsp);
	case ZDO_MSG_CB_REGISTER:
		return zdo_msg_cb_register(stack, req, rsp);
	case ZDO_STARTUP_FROM_APP:
		return zdo_startup_from_app(stack, req, rsp);
	case ZDO_EXT_ROUTE_DISC:
		return zdo_ext_route_disc(req, rsp);
	case ZDO_EXT_ROUTE_CHK:
		return zdo_ext_route_chk(req, rsp);
	case ZDO_EXT_NWK_INFO:
		return zdo_ext_nwk_info(stack, rsp);
	case ZDO_EXT_FIND_GROUP:
		return zdo_ext_find_group(stack, req, rsp);
	case ZDO_EXT_ADD_GROUP:
		return zdo_ext_add_group(stack, req, rsp);
	}
	return MT_ERR_COMMAND;
}

/* ------------------------------------------------------------------------------------------ */
/* AF */

static int af_register(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp)
{
	const uint8_t *data = req->data;
	struct zb_ep endpoint = {.used = true};
	size_t offset = 8;

	if (req->len < 9U) {
		return MT_ERR_LENGTH;
	}
	endpoint.ep = data[0];
	endpoint.profile = mt_get_u16(&data[1]);
	endpoint.device = mt_get_u16(&data[3]);
	endpoint.version = data[5];
	endpoint.nin = data[7];
	if (endpoint.nin > ZB_EP_CLUSTERS || req->len < offset + 2U * endpoint.nin + 1U) {
		return status_rsp(rsp, STATUS_INVALID_PARAM);
	}
	for (int i = 0; i < endpoint.nin; i++, offset += 2) {
		endpoint.in[i] = mt_get_u16(&data[offset]);
	}
	endpoint.nout = data[offset++];
	if (endpoint.nout > ZB_EP_CLUSTERS || req->len < offset + 2U * endpoint.nout) {
		return status_rsp(rsp, STATUS_INVALID_PARAM);
	}
	for (int i = 0; i < endpoint.nout; i++, offset += 2) {
		endpoint.out[i] = mt_get_u16(&data[offset]);
	}
	/* Endpoint 0 is the ZDO and 0xFF the broadcast endpoint; 242 is Green Power. */
	if (endpoint.ep == 0U || endpoint.ep == 0xFFU) {
		return status_rsp(rsp, STATUS_INVALID_PARAM);
	}

	/* A second registration of an endpoint replaces the first. */
	for (int i = 0; i < ZB_EP_MAX; i++) {
		if (stack->eps[i].used && stack->eps[i].ep == endpoint.ep) {
			stack->eps[i] = endpoint;
			return status_rsp(rsp, STATUS_OK);
		}
	}
	for (int i = 0; i < ZB_EP_MAX; i++) {
		if (!stack->eps[i].used) {
			stack->eps[i] = endpoint;
			return status_rsp(rsp, STATUS_OK);
		}
	}
	return status_rsp(rsp, STATUS_FAIL);
}

/* Answer a ZDO request the host sent to this device, the way the stack's own ZDO would. */
static void local_zdo(struct zb_stack *stack, uint16_t cluster, const uint8_t *data, size_t len,
		      bool unicast)
{
	uint8_t body[64];
	size_t body_len;
	uint8_t tsn;

	if (len < 1U) {
		return;
	}
	tsn = data[0];
	data++;
	len--;

	switch (cluster) {
	case ZCL_MGMT_PERMIT_JOIN_REQ:
		if (len >= 2U) {
			permit_from_zdo(stack, data[0]);
			if (unicast) {
				body[0] = STATUS_OK;
				msg_cb_incoming(stack, NWK_COORDINATOR, false, cluster | ZCL_RSP_BIT, tsn, body, 1, true);
			}
		}
		return;
	case ZCL_MGMT_NWK_UPDATE_REQ:
		/* channels, scan duration, scan count (+ more for 0xFE and 0xFF) */
		if (len < 6U) {
			return;
		}
		if (data[4] == NWK_UPDATE_CHANNEL_CHANGE) {
			uint32_t mask = mt_get_u32(data);

			if (__builtin_popcount(mask) == 1) {
				(void)zb_net_change_channel(&stack->net, (uint8_t)__builtin_ctz(mask));
			}
		} else if (data[4] <= NWK_UPDATE_SCAN_MAX) {
			(void)zb_net_energy_scan(&stack->net, mt_get_u32(data), data[4],
						 ESCAN_TAG_LOOPBACK | tsn);
		}
		return;
	default:
		body_len = zdo_body(stack, cluster, data, len, unicast, false, body);
		if (body_len > 0U) {
			msg_cb_incoming(stack, NWK_COORDINATOR, false, cluster | ZCL_RSP_BIT, tsn, body, body_len, true);
		}
		return;
	}
}

/*
 * Send what the host asked for: application data from a registered endpoint (its profile) or a
 * ZDO frame (endpoint 0). The outcome follows as AF_DATA_CONFIRM for application data.
 */
static int af_send(struct zb_stack *stack, bool bcast, uint16_t dst, uint8_t dst_ep, uint8_t src_ep,
		   uint16_t cluster, uint8_t tsn, uint8_t options, const uint8_t *data, size_t len,
		   struct mt_frame *rsp)
{
	struct zb_aps_tx aps_tx = {
		.dst = dst,
		.broadcast = bcast,
		.src_ep = src_ep,
		.dst_ep = dst_ep,
		.cluster = cluster,
		.ack_req = (options & AF_OPTION_ACK_REQUEST) != 0U,
		.confirm = dst_ep != 0U && !bcast,
		.tag = ((uint32_t)src_ep << 8) | tsn,
		.data = data,
		.len = len,
	};
	int ret;

	if (src_ep != 0U) {
		bool found = false;

		for (int i = 0; i < ZB_EP_MAX && !found; i++) {
			if (stack->eps[i].used && stack->eps[i].ep == src_ep) {
				aps_tx.profile = stack->eps[i].profile;
				found = true;
			}
		}
		if (!found) {
			return status_rsp(rsp, STATUS_INVALID_PARAM);
		}
	}
	ret = zb_net_send(&stack->net, &aps_tx);
	return status_rsp(rsp, ret == 0 ? STATUS_OK
				       : ret == -EMSGSIZE ? STATUS_INVALID_PARAM
							: ret == -ENOMEM ? STATUS_BUFFER_FULL : STATUS_FAIL);
}

static int af_data_request_ext(struct zb_stack *stack, const struct mt_frame *req, struct mt_frame *rsp)
{
	const uint8_t *data = req->data;
	uint16_t dst, cluster, dlen;
	uint8_t mode, dst_ep, src_ep, tsn;

	if (req->len < 20U) {
		return MT_ERR_LENGTH;
	}
	mode = data[0];
	dst = mt_get_u16(&data[1]);
	dst_ep = data[9];
	src_ep = data[12];
	cluster = mt_get_u16(&data[13]);
	tsn = data[15];
	dlen = mt_get_u16(&data[18]);
	if (req->len != 20U + dlen) {
		return MT_ERR_LENGTH;
	}
	if (mode != AF_ADDR_NWK && mode != AF_ADDR_BROADCAST) {
		return status_rsp(rsp, STATUS_FAIL); /* group and IEEE addressing: not supported */
	}

	if (dst_ep == 0U && for_me(dst)) {
		/* ZDO to this device (or a broadcast, which includes it). */
		local_zdo(stack, cluster, &data[20], dlen, dst == NWK_COORDINATOR);
		if (dst == NWK_COORDINATOR) {
			return status_rsp(rsp, STATUS_OK);
		}
	} else if (dst == NWK_COORDINATOR) {
		return status_rsp(rsp, STATUS_FAIL); /* no application endpoints on this side */
	}
	return af_send(stack, mode == AF_ADDR_BROADCAST, dst, dst_ep, src_ep, cluster, tsn, data[16], &data[20],
		       dlen, rsp);
}

int znp_af_handler(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	struct zb_stack *stack = stk(znp);

	switch (req->cmd) {
	case AF_REGISTER:
		return af_register(stack, req, rsp);
	case AF_DATA_REQUEST_EXT:
		return af_data_request_ext(stack, req, rsp);
	case AF_DATA_REQUEST: {
		/* dst, dst ep, src ep, cluster, transaction, options, radius, length, data */
		const uint8_t *data = req->data;

		if (req->len < 10U || req->len != 10U + data[9]) {
			return MT_ERR_LENGTH;
		}
		if (mt_get_u16(data) == NWK_COORDINATOR) {
			return status_rsp(rsp, STATUS_FAIL);
		}
		return af_send(stack, false, mt_get_u16(data), data[2], data[3], mt_get_u16(&data[4]), data[6], data[7],
			       &data[10], data[9], rsp);
	}
	}
	return MT_ERR_COMMAND;
}
