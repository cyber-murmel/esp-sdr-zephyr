/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Stack assembly: see include/zigbee/zb_stack.h.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <zigbee/zb_stack.h>

#define TRACE_HEX_MAX 96

void zb_stack_trace(struct zb_stack *stack, uint8_t level, const char *fmt, ...)
{
	char line[MT_MAX_PAYLOAD];
	va_list ap;
	int written;

	if (stack->trace_level < level) {
		return;
	}
	va_start(ap, fmt);
	written = vsnprintf(line + 1, sizeof(line) - 1, fmt, ap);
	va_end(ap);
	if (written < 0) {
		return;
	}
	written = MIN(written, (int)sizeof(line) - 2);
	line[0] = (char)level;
	znp_send_areq(stack->znp, MT_DEBUG, 0x80, line, (uint8_t)(written + 1));
}

/* Every frame the MAC sends or receives, as hex. */
static void mac_trace(void *ctx, bool is_tx, const uint8_t *frame, size_t frame_len, uint8_t lqi, int8_t rssi)
{
	struct zb_stack *stack = CONTAINER_OF(ctx, struct zb_stack, net);
	char hex[2 * TRACE_HEX_MAX + 1];
	size_t shown_len = MIN(frame_len, (size_t)TRACE_HEX_MAX);

	if (stack->trace_level < 2U) {
		return;
	}
	for (size_t i = 0; i < shown_len; i++) {
		snprintf(&hex[2 * i], 3, "%02x", frame[i]);
	}
	zb_stack_trace(stack, 2, "%s %u lqi=%u rssi=%d %s%s", is_tx ? "TX" : "RX", (unsigned int)frame_len, lqi,
		       rssi, hex, shown_len < frame_len ? "..." : "");
}

int zb_stack_init(struct zb_stack *stack, struct znp *znp, struct znp_nv *nv_store,
		  const struct zb_radio_ops *radio, void *rctx, const uint8_t default_eui[8],
		  k_thread_stack_t *mac_stack, size_t mac_stack_size, int mac_prio)
{
	struct zb_mac_up mac_up;

	memset(stack, 0, sizeof(*stack));
	stack->znp = znp;
	stack->nv = nv_store;
	memcpy(stack->default_eui, default_eui, 8);
	znp->stack = stack;

	zb_net_mac_up(&stack->net, &mac_up);
	mac_up.trace = mac_trace;
	zb_mac_init(&stack->mac, radio, rctx, &mac_up, default_eui);
	zb_mac_run(&stack->mac, mac_stack, mac_stack_size, mac_prio);
	zb_net_init(&stack->net, &stack->mac, nv_store, &zb_stack_net_cb);
	stack->net.cb.ctx = stack;

	znp_register(znp, MT_APP_CNF, znp_appcnf_handler);
	znp_register(znp, MT_ZDO, znp_zdo_handler);
	znp_register(znp, MT_AF, znp_af_handler);
	znp_register(znp, MT_DEBUG, znp_debug_handler);

	zb_stack_reset(stack, 0xFF);
	return 0;
}

/* The range the radio and Z-Stack hosts deal in. */
#define TXPOWER_MIN (-20)
#define TXPOWER_MAX 20

int8_t zb_stack_set_txpower(struct zb_stack *stack, int8_t dbm)
{
	dbm = (int8_t)CLAMP(dbm, TXPOWER_MIN, TXPOWER_MAX);
	(void)zb_mac_set_txpower(&stack->mac, dbm);
	return dbm;
}

void zb_stack_reset(struct zb_stack *stack, uint8_t type)
{
	/* Flush what the host wrote, then boot from NV as a restart would. */
	(void)znp_nv_flush(stack->nv);
	(void)zb_net_boot(&stack->net, stack->default_eui);
	memcpy(stack->znp->cfg.ext_addr, zb_net_eui(&stack->net), 8);
	memset(stack->eps, 0, sizeof(stack->eps));
	memset(stack->groups, 0, sizeof(stack->groups));
	if (type != 0xFFU) {
		znp_send_reset_ind(stack->znp, ZNP_RESET_EXTERNAL);
	}
}
