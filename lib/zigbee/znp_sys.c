/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * MT SYS and UTIL commands: liveness, version, identity and the NV item store.
 */
#include <errno.h>
#include <string.h>

#include <zigbee/zb_stack.h>
#include <zigbee/znp.h>

#include "znp_priv.h"

enum {
	SYS_RESET_REQ = 0x00,
	SYS_PING = 0x01,
	SYS_VERSION = 0x02,
	SYS_SET_EXT_ADDR = 0x03,
	SYS_GET_EXT_ADDR = 0x04,
	SYS_OSAL_NV_ITEM_INIT = 0x07,
	SYS_OSAL_NV_READ = 0x08,
	SYS_OSAL_NV_WRITE = 0x09,
	SYS_OSAL_NV_DELETE = 0x12,
	SYS_OSAL_NV_LENGTH = 0x13,
	SYS_STACK_TUNE = 0x0F,
	SYS_SET_TX_POWER = 0x14,
	SYS_OSAL_NV_READ_EXT = 0x1C,
	SYS_OSAL_NV_WRITE_EXT = 0x1D,
	SYS_NV_CREATE = 0x30,
	SYS_NV_DELETE = 0x31,
	SYS_NV_LENGTH = 0x32,
	SYS_NV_READ = 0x33,
	SYS_NV_WRITE = 0x34,
};

enum {
	UTIL_GET_DEVICE_INFO = 0x00,
	UTIL_LED_CONTROL = 0x0A,
	UTIL_ASSOC_FIND_DEVICE = 0x49,
	UTIL_ASSOC_GET_WITH_ADDRESS = 0x4A,
	UTIL_ASSOC_REMOVE = 0x63,
	UTIL_ASSOC_ADD = 0x64,
};

/* associated_devices_t node relations. */
#define REL_CHILD_RFD_RX_IDLE 2
#define REL_CHILD_FFD_RX_IDLE 4
#define REL_NOT_USED          0xFF

/* User-supplied code revision in SYS_VERSION (a build date). */
#define ZNP_CODE_REVISION 20261014U
/* The host takes one NV chunk per request; stay below the 250 byte frame. */
#define NV_CHUNK          240
/* Size of Z-Stack 3.30's associated_devices_t on a 32 bit ARM: tells hosts how it aligns. */
#define ASSOC_DEV_BYTES   36

#define U16(p) mt_get_u16(p)

/* Status for a failed NV lookup or access. */
static uint8_t nv_status(int err)
{
	switch (err) {
	case 0:
		return MT_STATUS_SUCCESS;
	case -EINVAL:
		return MT_STATUS_INVALID_PARAMETER;
	default:
		return MT_STATUS_NV_OPER_FAILED;
	}
}

/* Apply a transmit power: through the stack to the radio, else the app's hook. */
static int8_t set_tx_power(struct znp *znp, int8_t dbm)
{
	if (znp->stack != NULL) {
		return zb_stack_set_txpower(znp->stack, dbm);
	}
	return znp->cfg.set_tx_power != NULL ? znp->cfg.set_tx_power(znp->cfg.user, dbm) : dbm;
}

static int status_only(struct mt_frame *rsp, uint8_t status)
{
	rsp->data[0] = status;
	rsp->len = 1;
	return 0;
}

/* SRSP: status, length byte, then up to @p want bytes of the item from @p off. */
static int nv_read_rsp(struct znp *znp, struct mt_frame *rsp, struct znp_nv_key key, uint16_t off,
		       uint16_t want)
{
	int read_len = znp_nv_read(znp->cfg.nv, key, off, &rsp->data[2], MIN(want, NV_CHUNK));

	if (read_len < 0) {
		rsp->data[0] = nv_status(read_len);
		rsp->data[1] = 0;
		rsp->len = 2;
		return 0;
	}
	rsp->data[0] = MT_STATUS_SUCCESS;
	rsp->data[1] = (uint8_t)read_len;
	rsp->len = (uint8_t)(2 + read_len);
	return 0;
}

/* The key of an extended NV request: system, item id, sub id. */
static struct znp_nv_key ext_nv_key(const uint8_t *data)
{
	return (struct znp_nv_key){.sys = data[0], .item = U16(data + 1), .sub = U16(data + 3)};
}

/* id, item length, initial value length, initial value */
static int nv_item_init(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	struct znp_nv_key key;
	int ret;

	if (len < 5U || len < 5U + data[4]) {
		return MT_ERR_LENGTH;
	}
	key = znp_nv_osal(U16(data));
	if (znp_nv_len(znp->cfg.nv, key) != 0U) {
		return status_only(rsp, MT_STATUS_SUCCESS);
	}
	ret = znp_nv_create(znp->cfg.nv, key, U16(data + 2), data + 5, MIN(data[4], U16(data + 2)));
	return status_only(rsp, ret == 0 ? MT_STATUS_NV_ITEM_UNINIT : MT_STATUS_NV_OPER_FAILED);
}

static int nv_read_item(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	if (len != 3U) {
		return MT_ERR_LENGTH;
	}
	return nv_read_rsp(znp, rsp, znp_nv_osal(U16(data)), data[2], NV_CHUNK);
}

static int nv_read_item_ext(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	if (len != 4U) {
		return MT_ERR_LENGTH;
	}
	return nv_read_rsp(znp, rsp, znp_nv_osal(U16(data)), U16(data + 2), NV_CHUNK);
}

/* id, offset, length, value */
static int nv_write_item(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	if (len < 4U || len != 4U + data[3]) {
		return MT_ERR_LENGTH;
	}
	return status_only(rsp, nv_status(znp_nv_write(znp->cfg.nv, znp_nv_osal(U16(data)), data[2],
						       data + 4, data[3])));
}

/* id, offset (16 bit), length (16 bit), value */
static int nv_write_item_ext(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	if (len < 6U || len != 6U + U16(data + 4)) {
		return MT_ERR_LENGTH;
	}
	return status_only(rsp, nv_status(znp_nv_write(znp->cfg.nv, znp_nv_osal(U16(data)), U16(data + 2),
						       data + 6, U16(data + 4))));
}

static int nv_delete_item(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	struct znp_nv_key key;

	if (len != 4U) {
		return MT_ERR_LENGTH;
	}
	key = znp_nv_osal(U16(data));
	if (znp_nv_len(znp->cfg.nv, key) != U16(data + 2)) {
		return status_only(rsp, znp_nv_len(znp->cfg.nv, key) == 0U ? MT_STATUS_NV_OPER_FAILED
									   : MT_STATUS_NV_BAD_ITEM_LEN);
	}
	return status_only(rsp, nv_status(znp_nv_delete(znp->cfg.nv, key)));
}

static int nv_item_length(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	if (len != 2U) {
		return MT_ERR_LENGTH;
	}
	mt_put_u16(rsp->data, znp_nv_len(znp->cfg.nv, znp_nv_osal(U16(data))));
	rsp->len = 2;
	return 0;
}

static int nv_create_ext(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	struct znp_nv_key key;
	int ret;

	if (len != 9U) {
		return MT_ERR_LENGTH;
	}
	key = ext_nv_key(data);
	if (mt_get_u32(data + 5) > UINT16_MAX) {
		return status_only(rsp, MT_STATUS_INVALID_PARAMETER);
	}
	if (znp_nv_len(znp->cfg.nv, key) != 0U) {
		return status_only(rsp, MT_STATUS_SUCCESS);
	}
	ret = znp_nv_create(znp->cfg.nv, key, (uint16_t)mt_get_u32(data + 5), NULL, 0);
	/* herdsman insists on 0 here, zigpy-znp takes 0 as well as NV_ITEM_UNINIT. */
	return status_only(rsp, ret == 0 ? MT_STATUS_SUCCESS : MT_STATUS_NV_OPER_FAILED);
}

static int nv_delete_ext(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	if (len != 5U) {
		return MT_ERR_LENGTH;
	}
	return status_only(rsp, nv_status(znp_nv_delete(znp->cfg.nv, ext_nv_key(data))));
}

static int nv_length_ext(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	if (len != 5U) {
		return MT_ERR_LENGTH;
	}
	mt_put_u32(rsp->data, znp_nv_len(znp->cfg.nv, ext_nv_key(data)));
	rsp->len = 4;
	return 0;
}

/* system, item, sub, offset (16 bit), length */
static int nv_read_ext(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	if (len != 8U) {
		return MT_ERR_LENGTH;
	}
	return nv_read_rsp(znp, rsp, ext_nv_key(data), U16(data + 5), data[7]);
}

/* system, item, sub, offset (16 bit), length, value */
static int nv_write_ext(struct znp *znp, const uint8_t *data, uint8_t len, struct mt_frame *rsp)
{
	if (len < 8U || len != 8U + data[7]) {
		return MT_ERR_LENGTH;
	}
	return status_only(rsp, nv_status(znp_nv_write(znp->cfg.nv, ext_nv_key(data), U16(data + 5),
						       data + 8, data[7])));
}

static int sys_nv(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	switch (req->cmd) {
	case SYS_OSAL_NV_ITEM_INIT:
		return nv_item_init(znp, req->data, req->len, rsp);
	case SYS_OSAL_NV_READ:
		return nv_read_item(znp, req->data, req->len, rsp);
	case SYS_OSAL_NV_READ_EXT:
		return nv_read_item_ext(znp, req->data, req->len, rsp);
	case SYS_OSAL_NV_WRITE:
		return nv_write_item(znp, req->data, req->len, rsp);
	case SYS_OSAL_NV_WRITE_EXT:
		return nv_write_item_ext(znp, req->data, req->len, rsp);
	case SYS_OSAL_NV_DELETE:
		return nv_delete_item(znp, req->data, req->len, rsp);
	case SYS_OSAL_NV_LENGTH:
		return nv_item_length(znp, req->data, req->len, rsp);
	case SYS_NV_CREATE:
		return nv_create_ext(znp, req->data, req->len, rsp);
	case SYS_NV_DELETE:
		return nv_delete_ext(znp, req->data, req->len, rsp);
	case SYS_NV_LENGTH:
		return nv_length_ext(znp, req->data, req->len, rsp);
	case SYS_NV_READ:
		return nv_read_ext(znp, req->data, req->len, rsp);
	case SYS_NV_WRITE:
		return nv_write_ext(znp, req->data, req->len, rsp);
	}
	return MT_ERR_COMMAND;
}

int znp_sys_handler(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	switch (req->cmd) {
	case SYS_RESET_REQ:
		/* AREQ: type 0 hard, 1 soft, 2 shutdown (treated as a soft reset). */
		if (req->len != 1U) {
			return 0;
		}
		if (znp->stack != NULL) {
			zb_stack_reset(znp->stack, req->data[0]);
		} else if (znp->cfg.reset != NULL) {
			znp->cfg.reset(znp->cfg.user, req->data[0]);
		} else {
			znp_send_reset_ind(znp, ZNP_RESET_EXTERNAL);
		}
		return 0;
	case SYS_PING:
		mt_put_u16(rsp->data, znp->caps);
		rsp->len = 2;
		return 0;
	case SYS_VERSION: {
		const uint8_t version[] = {ZNP_TRANSPORT_REV, ZNP_PRODUCT_ID, ZNP_VERSION_MAJOR,
				     ZNP_VERSION_MINOR, ZNP_VERSION_MAINT};

		memcpy(rsp->data, version, sizeof(version));
		mt_put_u32(&rsp->data[5], ZNP_CODE_REVISION);
		/* No bootloader: build type 0, revision "not supported". */
		rsp->data[9] = 0;
		mt_put_u32(&rsp->data[10], 0xFFFFFFFFU);
		rsp->len = 14;
		return 0;
	}
	case SYS_SET_EXT_ADDR:
		if (req->len != 8U) {
			return MT_ERR_LENGTH;
		}
		memcpy(znp->cfg.ext_addr, req->data, 8);
		if (znp->cfg.nv != NULL) {
			(void)znp_nv_set(znp->cfg.nv, znp_nv_osal(0x0001), req->data, 8);
		}
		return status_only(rsp, MT_STATUS_SUCCESS);
	case SYS_GET_EXT_ADDR:
		memcpy(rsp->data, znp->cfg.ext_addr, 8);
		rsp->len = 8;
		return 0;
	case SYS_STACK_TUNE:
		/* operation 0: transmit power in dBm (reply: the value in force); 1: rx on idle */
		if (req->len != 2U) {
			return MT_ERR_LENGTH;
		}
		if (req->data[0] == 0U) {
			znp->tx_power = set_tx_power(znp, (int8_t)req->data[1]);
			rsp->data[0] = (uint8_t)znp->tx_power;
		} else {
			rsp->data[0] = 0;
		}
		rsp->len = 1;
		return 0;
	case SYS_SET_TX_POWER:
		if (req->len != 1U) {
			return MT_ERR_LENGTH;
		}
		znp->tx_power = set_tx_power(znp, (int8_t)req->data[0]);
		/* Z-Stack 3.30: a status (0 = success). */
		return status_only(rsp, MT_STATUS_SUCCESS);
	}
	return sys_nv(znp, req, rsp);
}

/* The 36 byte associated_devices_t of a child, or the "not used" one. */
static void assoc_struct(struct mt_frame *rsp, const struct zb_child *child, int idx)
{
	memset(rsp->data, 0xFF, ASSOC_DEV_BYTES);
	if (child != NULL) {
		memset(rsp->data, 0, ASSOC_DEV_BYTES);
		mt_put_u16(&rsp->data[0], child->nwk);
		mt_put_u16(&rsp->data[2], (uint16_t)idx);
		rsp->data[4] = (child->cap & ZB_CAP_FFD) != 0U ? REL_CHILD_FFD_RX_IDLE : REL_CHILD_RFD_RX_IDLE;
	} else {
		rsp->data[4] = REL_NOT_USED;
	}
	rsp->len = ASSOC_DEV_BYTES;
}

static bool child_listed(const struct zb_child *child)
{
	return child->used && !child->tentative;
}

/* Write the NWK addresses of up to 16 joined children at @p out; returns how many. */
static uint8_t list_child_addresses(const struct zb_net *net, uint8_t *out)
{
	uint8_t count = 0;

	for (int i = 0; i < ZB_NET_MAX_CHILDREN && count < 16U; i++) {
		if (child_listed(&net->children[i])) {
			mt_put_u16(&out[2 * count], net->children[i].nwk);
			count++;
		}
	}
	return count;
}

/* status, IEEE, NWK, device type, state, associated devices (count, NWK list) */
static int util_get_device_info(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	struct zb_stack *stack = znp->stack;
	uint8_t count = 0;

	ARG_UNUSED(req);
	rsp->data[0] = MT_STATUS_SUCCESS;
	memcpy(&rsp->data[1], znp->cfg.ext_addr, 8);
	mt_put_u16(&rsp->data[9], stack != NULL && stack->net.formed ? 0x0000 : 0xFFFE);
	rsp->data[11] = 1; /* coordinator */
	rsp->data[12] = stack != NULL ? stack->net.dev_state : 0;
	if (stack != NULL) {
		count = list_child_addresses(&stack->net, &rsp->data[14]);
	}
	rsp->data[13] = count;
	rsp->len = (uint8_t)(14U + 2U * count);
	return 0;
}

static int util_led_control(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	ARG_UNUSED(znp);
	if (req->len != 2U) {
		return MT_ERR_LENGTH;
	}
	return status_only(rsp, MT_STATUS_SUCCESS);
}

/* Index into the children table of the @p ordinal-th listed child, or -1. */
static int find_listed_child(const struct zb_net *net, uint8_t ordinal)
{
	for (int i = 0, listed = 0; i < ZB_NET_MAX_CHILDREN; i++) {
		if (child_listed(&net->children[i]) && listed++ == ordinal) {
			return i;
		}
	}
	return -1;
}

static int util_assoc_find_device(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	struct zb_stack *stack = znp->stack;
	int found = -1;

	if (req->len != 1U) {
		return MT_ERR_LENGTH;
	}
	if (stack != NULL) {
		found = find_listed_child(&stack->net, req->data[0]);
	}
	assoc_struct(rsp, stack != NULL && found >= 0 ? &stack->net.children[found] : NULL, found);
	return 0;
}

/* IEEE address (all zero: look up by the short address), short address */
static int util_assoc_get_with_address(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	static const uint8_t zero[8];
	struct zb_stack *stack = znp->stack;
	struct zb_child *child = NULL;

	if (req->len != 10U) {
		return MT_ERR_LENGTH;
	}
	if (stack != NULL) {
		child = memcmp(req->data, zero, 8) == 0
				? zb_net_child_by_nwk(&stack->net, mt_get_u16(&req->data[8]))
				: zb_net_child_by_ext(&stack->net, req->data);
	}
	assoc_struct(rsp, child != NULL && !child->tentative ? child : NULL,
		     child != NULL ? (int)(child - stack->net.children) : -1);
	return 0;
}

static int util_assoc_remove(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	struct zb_stack *stack = znp->stack;

	if (req->len != 8U) {
		return MT_ERR_LENGTH;
	}
	return status_only(rsp, stack != NULL && zb_net_child_remove(&stack->net, req->data) >= 0
					? MT_STATUS_SUCCESS
					: MT_STATUS_FAILURE);
}

/* short address, IEEE address, node relation */
static int util_assoc_add(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	struct zb_stack *stack = znp->stack;
	bool relation_is_rfd;

	if (req->len != 11U) {
		return MT_ERR_LENGTH;
	}
	relation_is_rfd = req->data[10] == REL_CHILD_RFD_RX_IDLE || req->data[10] == 1U;
	return status_only(rsp, stack != NULL &&
					zb_net_child_add(&stack->net, mt_get_u16(req->data), &req->data[2],
							 relation_is_rfd ? 0x80 : 0x8E) >= 0
					? MT_STATUS_SUCCESS
					: MT_STATUS_FAILURE);
}

int znp_util_handler(struct znp *znp, const struct mt_frame *req, struct mt_frame *rsp)
{
	switch (req->cmd) {
	case UTIL_GET_DEVICE_INFO:
		return util_get_device_info(znp, req, rsp);
	case UTIL_LED_CONTROL:
		return util_led_control(znp, req, rsp);
	case UTIL_ASSOC_FIND_DEVICE:
		return util_assoc_find_device(znp, req, rsp);
	case UTIL_ASSOC_GET_WITH_ADDRESS:
		return util_assoc_get_with_address(znp, req, rsp);
	case UTIL_ASSOC_REMOVE:
		return util_assoc_remove(znp, req, rsp);
	case UTIL_ASSOC_ADD:
		return util_assoc_add(znp, req, rsp);
	}
	return MT_ERR_COMMAND;
}
