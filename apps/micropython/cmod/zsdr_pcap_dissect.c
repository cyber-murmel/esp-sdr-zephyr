/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The Pcap app's dissector in C (zsdr_pcap_dissect.h): eggs/pcap/pcap_view.py's _ble(),
 * _ble_ext(), _ble_data(), _ad(), _wpan(), _wpan_addr() and _burst() statement by statement. A
 * read past the record's end ends the dissection there, as the Python's IndexError does: what
 * was set stays, the kind becomes "malformed" (the Python assigns a statement's result only
 * once all its reads succeeded; so does this).
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "zsdr_pcap_dissect.h"

#define IF_BLE   0U
#define IF_WPAN  1U
#define IF_BURST 2U
#define ADV_AA   0x8E89BED6U
#define BF_SKIPPED 0x0200U
#define BURST_HDR_LEN 52U

static const char *const adv_types[] = {"ADV_IND",  "ADV_DIRECT",  "ADV_NONCONN",
					"SCAN_REQ", "SCAN_RSP",    "CONNECT_IND",
					"ADV_SCAN", "ADV_EXT",     "AUX_CONN_RSP"};
static const char *const wpan_types[] = {"Beacon", "Data", "Ack",  "Cmd",
					 "Rsvd",   "Multi", "Frag", "Ext"};
static const char *const modulations[] = {"?",   "CW",   "OOK",  "2FSK", "4FSK",
					  "MSK", "BPSK", "QPSK", "Wide"};
static const char *const phys[] = {"LE 1M", "LE 2M", "LE Coded", "?"};
static const char *const aux_phys[] = {"1M", "2M", "Coded", "?"};

struct name {
	uint16_t id;
	const char *s;
};

static const struct name ll_ctrl[] = {
	{0x00, "CONN_UPDATE"}, {0x01, "CHAN_MAP"}, {0x02, "TERMINATE"},  {0x03, "ENC_REQ"},
	{0x04, "ENC_RSP"},     {0x0C, "VERSION"},  {0x14, "LENGTH_REQ"}, {0x15, "LENGTH_RSP"},
};
static const struct name companies[] = {
	{0x004C, "Apple"},  {0x0006, "Microsoft"}, {0x0075, "Samsung"}, {0x00E0, "Google"},
	{0x0059, "Nordic"}, {0x02E5, "Espressif"}, {0x0499, "Ruuvi"},   {0x0157, "Huami"},
	{0x038F, "Xiaomi"}, {0x0087, "Garmin"},
};
static const struct name wpan_cmds[] = {
	{0x01, "AssocReq"}, {0x02, "AssocRsp"},  {0x03, "Disassoc"}, {0x04, "DataReq"},
	{0x05, "PanConflict"}, {0x06, "Orphan"}, {0x07, "BeaconReq"}, {0x08, "Realign"},
	{0x09, "GtsReq"},
};

static const char *lookup(const struct name *table, size_t count, uint32_t id)
{
	for (size_t k = 0; k < count; k++) {
		if (table[k].id == id) {
			return table[k].s;
		}
	}
	return NULL;
}

/* ---- text ---- */

static void t_clear(struct zsdr_pcap_text *out)
{
	out->len = 0U;
}

static void t_add(struct zsdr_pcap_text *out, const char *src, size_t length)
{
	length = length < ZSDR_PCAP_FIELD_MAX - out->len ? length : ZSDR_PCAP_FIELD_MAX - out->len;
	memcpy(&out->s[out->len], src, length);
	out->len = (uint16_t)(out->len + length);
}

static void t_str(struct zsdr_pcap_text *out, const char *src)
{
	t_add(out, src, strlen(src));
}

static void t_fmt(struct zsdr_pcap_text *out, const char *fmt, ...)
{
	char buf[64];
	va_list ap;
	int written;

	va_start(ap, fmt);
	written = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (written > 0) {
		t_add(out, buf, (size_t)written < sizeof(buf) ? (size_t)written : sizeof(buf) - 1U);
	}
}

static void t_set(struct zsdr_pcap_text *out, const struct zsdr_pcap_text *from)
{
	*out = *from;
}

/*
 * By hand what needs no printf: the board's vsnprintf() took most of a dissection (576 us a
 * packet on the S3 with it).
 */
static const char hexd[] = "0123456789abcdef";

static void t_x2(struct zsdr_pcap_text *out, uint32_t byte)
{
	const char chars[2] = {hexd[(byte >> 4) & 15U], hexd[byte & 15U]};

	t_add(out, chars, 2U);
}

/* "%0*x": at least width digits. */
static void t_x(struct zsdr_pcap_text *out, uint32_t value, unsigned int width)
{
	char digits[8];
	unsigned int count = 0;

	do {
		digits[7U - count++] = hexd[value & 15U];
		value >>= 4;
	} while (value != 0U || count < width);
	t_add(out, &digits[8U - count], count);
}

static void t_u(struct zsdr_pcap_text *out, uint32_t value)
{
	char digits[10];
	unsigned int count = 0;

	do {
		digits[9U - count++] = (char)('0' + value % 10U);
		value /= 10U;
	} while (value != 0U);
	t_add(out, &digits[10U - count], count);
}

/* binascii.hexlify(bytes(reversed(b)), ":"): an address, least significant byte first. */
static void t_mac(struct zsdr_pcap_text *out, const uint8_t *bytes, size_t count)
{
	t_clear(out);
	for (size_t k = count; k > 0; k--) {
		if (k != count) {
			t_add(out, ":", 1U);
		}
		t_x2(out, bytes[k - 1U]);
	}
}

static void t_hex(struct zsdr_pcap_text *out, const uint8_t *bytes, size_t count)
{
	for (size_t k = 0; k < count; k++) {
		t_x2(out, bytes[k]);
	}
}

/* bytes.decode()'s check: well-formed UTF-8, no overlong form, surrogate or code past U+10FFFF. */
static bool utf8_ok(const uint8_t *bytes, size_t length)
{
	size_t k = 0;

	while (k < length) {
		uint8_t lead = bytes[k];
		size_t more;
		uint32_t codepoint, min;

		if (lead < 0x80U) {
			k++;
			continue;
		} else if ((lead & 0xE0U) == 0xC0U) {
			more = 1U;
			codepoint = lead & 0x1FU;
			min = 0x80U;
		} else if ((lead & 0xF0U) == 0xE0U) {
			more = 2U;
			codepoint = lead & 0x0FU;
			min = 0x800U;
		} else if ((lead & 0xF8U) == 0xF0U) {
			more = 3U;
			codepoint = lead & 0x07U;
			min = 0x10000U;
		} else {
			return false;
		}
		for (size_t j = 1; j <= more; j++) {
			if (k + j >= length || (bytes[k + j] & 0xC0U) != 0x80U) {
				return false;
			}
			codepoint = (codepoint << 6) | (bytes[k + j] & 0x3FU);
		}
		if (codepoint < min || codepoint > 0x10FFFFU ||
		    (codepoint >= 0xD800U && codepoint <= 0xDFFFU)) {
			return false;
		}
		k += 1U + more;
	}
	return true;
}

/*
 * _eng(): 50000 -> "50 k" + unit, "{:.2f}" of the value over the step, trailing zeros dropped.
 * The hundredths in integers: rounded as printf rounds the double v / div unless v / div lies
 * exactly halfway, where only the double's own error decides (printf then).
 */
static int eng_digits(char *buf, size_t cap, uint32_t value, uint32_t div)
{
	const uint64_t scaled = (uint64_t)value * 100U;
	uint64_t hundredths = scaled / div;
	const uint64_t rem = scaled % div;
	int length;

	if (2U * rem == div) {
		length = snprintf(buf, cap, "%.2f", (double)value / (double)div);
	} else {
		struct zsdr_pcap_text digits = {0};

		if (2U * rem > div) {
			hundredths++;
		}
		t_u(&digits, (uint32_t)(hundredths / 100U));
		t_add(&digits, ".", 1U);
		t_add(&digits, &"0123456789"[hundredths % 100U / 10U], 1U);
		t_add(&digits, &"0123456789"[hundredths % 10U], 1U);
		memcpy(buf, digits.s, digits.len);
		length = digits.len;
	}
	while (length > 0 && buf[length - 1] == '0') {
		length--;
	}
	while (length > 0 && buf[length - 1] == '.') {
		length--;
	}
	return length;
}

static void t_eng(struct zsdr_pcap_text *out, uint32_t value, const char *unit, bool space)
{
	static const struct {
		uint32_t div;
		const char *pre;
	} steps[] = {{1000000U, "M"}, {1000U, "k"}};

	for (size_t k = 0; k < 2U; k++) {
		if (value >= steps[k].div) {
			char buf[32];
			int length = eng_digits(buf, sizeof(buf), value, steps[k].div);

			t_add(out, buf, (size_t)length);
			t_str(out, space ? " " : "");
			t_str(out, steps[k].pre);
			t_str(out, unit);
			return;
		}
	}
	t_u(out, value);
	t_str(out, space ? " " : "");
	t_str(out, unit);
}

/* ---- reads that may run past the end ---- */

struct rd {
	const uint8_t *p;
	size_t len;
	bool bad;
};

static uint32_t u8(struct rd *reader, size_t offset)
{
	if (offset >= reader->len) {
		reader->bad = true;
		return 0U;
	}
	return reader->p[offset];
}

static uint32_t u16(struct rd *reader, size_t offset)
{
	return u8(reader, offset) | (u8(reader, offset + 1U) << 8);
}

static uint32_t u32(struct rd *reader, size_t offset)
{
	return u16(reader, offset) | (u16(reader, offset + 2U) << 16);
}

/* A slice: from at, n bytes at most (none past the end). */
static size_t span(const struct rd *reader, size_t offset, size_t want)
{
	if (offset >= reader->len) {
		return 0U;
	}
	return reader->len - offset < want ? reader->len - offset : want;
}

/* ---- Bluetooth LE ---- */

static uint32_t ble_channel(uint32_t rf_index)
{
	if (rf_index == 0U) {
		return 37U;
	}
	if (rf_index == 12U) {
		return 38U;
	}
	if (rf_index == 39U) {
		return 39U;
	}
	return rf_index < 12U ? rf_index - 1U : rf_index - 2U;
}

static void ad(const uint8_t *data, size_t length, struct zsdr_pcap_text *info)
{
	struct zsdr_pcap_text name = {0}, maker = {0};
	size_t k = 0;

	while (k + 1U < length) {
		const size_t entry_len = data[k];
		const uint8_t entry_type = data[k + 1U];
		const uint8_t *payload = &data[k + 2U];
		const size_t payload_len = entry_len - 1U;

		if (entry_len == 0U || k + 1U + entry_len > length) {
			break;
		}
		if (entry_type == 0x08U || entry_type == 0x09U) {
			t_clear(&name);
			if (utf8_ok(payload, payload_len)) {
				t_add(&name, (const char *)payload, payload_len);
			} else {
				t_hex(&name, payload, payload_len);
			}
		} else if (entry_type == 0xFFU && payload_len >= 2U) {
			const uint32_t cid = payload[0] | ((uint32_t)payload[1] << 8);
			const char *company =
				lookup(companies, sizeof(companies) / sizeof(companies[0]), cid);

			t_clear(&maker);
			if (company != NULL) {
				t_str(&maker, company);
			} else {
				t_str(&maker, "0x");
				t_x(&maker, cid, 4U);
			}
		}
		k += 1U + entry_len;
	}
	t_clear(info);
	if (name.len != 0U) {
		t_str(info, "\"");
		t_add(info, name.s, name.len);
		t_str(info, "\"");
	}
	if (maker.len != 0U) {
		if (info->len != 0U) {
			t_str(info, " ");
		}
		t_add(info, maker.s, maker.len);
	}
}

static void ble_ext(const uint8_t *payload, size_t length, struct zsdr_pcap_fields *fields)
{
	const size_t header_len = length > 0U ? (payload[0] & 0x3FU) : 0U;
	struct rd reader = {payload, length, false};
	uint32_t ext_flags;
	size_t k = 2;

	if (header_len == 0U || length < 1U + header_len) {
		return;
	}
	ext_flags = payload[1];
	if ((ext_flags & 0x01U) != 0U) {
		t_mac(&fields->src, &payload[k < length ? k : length], span(&reader, k, 6U));
		k += 6U;
	}
	if ((ext_flags & 0x02U) != 0U) {
		t_mac(&fields->dst, &payload[k < length ? k : length], span(&reader, k, 6U));
		k += 6U;
	}
	if ((ext_flags & 0x04U) != 0U) {
		k += 1U;
	}
	if ((ext_flags & 0x08U) != 0U) {
		k += 2U;
	}
	if ((ext_flags & 0x10U) != 0U && k + 3U <= 1U + header_len) {
		t_clear(&fields->info);
		t_str(&fields->info, "aux ch ");
		t_u(&fields->info, payload[k] & 0x3FU);
		t_str(&fields->info, " ");
		t_str(&fields->info, aux_phys[(payload[k + 2U] >> 5) & 3U]);
	}
}

static void ble_data(struct zsdr_pcap_fields *fields, uint32_t access_addr, uint32_t header0,
		     uint32_t length_field, struct rd *payload)
{
	const uint32_t llid = header0 & 3U;

	t_clear(&fields->src);
	t_str(&fields->src, "AA ");
	t_x(&fields->src, access_addr, 8U);
	if (llid == 3U && length_field != 0U) {
		const uint32_t ctrl_opcode = u8(payload, 0);
		const char *ctrl_name =
			lookup(ll_ctrl, sizeof(ll_ctrl) / sizeof(ll_ctrl[0]), ctrl_opcode);

		if (payload->bad) {
			return;
		}
		t_clear(&fields->kind);
		t_str(&fields->kind, "LL_");
		if (ctrl_name != NULL) {
			t_str(&fields->kind, ctrl_name);
		} else {
			t_str(&fields->kind, "CTRL 0x");
			t_x(&fields->kind, ctrl_opcode, 2U);
		}
	} else {
		t_clear(&fields->kind);
		t_str(&fields->kind, length_field == 0U ? "Empty"
				     : llid == 2U       ? "L2CAP"
							: "L2CAP+");
	}
	t_clear(&fields->info);
	t_str(&fields->info, ((header0 >> 3) & 1U) != 0U ? "SN 1" : "SN 0");
	t_str(&fields->info, ((header0 >> 2) & 1U) != 0U ? " NESN 1" : " NESN 0");
	t_str(&fields->info, (header0 & 0x10U) != 0U ? " MD" : "");
}

/* False: a read past the end. */
static bool ble(struct rd *reader, struct zsdr_pcap_fields *fields)
{
	uint32_t rf_index, flags, access_addr, header0, length_field, adv_type;
	size_t payload_len;
	const uint8_t *payload;

	rf_index = u8(reader, 0);
	flags = u16(reader, 8);
	if (reader->bad) {
		return false;
	}
	access_addr = u32(reader, 10);
	if (reader->bad) {
		return false;
	}
	t_clear(&fields->channel);
	t_u(&fields->channel, ble_channel(rf_index));
	t_clear(&fields->phy);
	t_str(&fields->phy, phys[(flags >> 14) & 3U]);
	if ((flags & 0x0400U) != 0U) {
		fields->ok = (flags & 0x0800U) != 0U ? 1 : 0;
	}
	header0 = u8(reader, 14);
	length_field = u8(reader, 15);
	if (reader->bad) {
		return false;
	}
	payload_len = span(reader, 16, length_field);
	payload = &reader->p[16U < reader->len ? 16U : reader->len];
	fields->length = length_field + 2U;
	if (access_addr != ADV_AA) {
		struct rd prd = {payload, payload_len, false};

		ble_data(fields, access_addr, header0, length_field, &prd);
		return !prd.bad;
	}
	adv_type = header0 & 0x0FU;
	t_clear(&fields->kind);
	if (adv_type < sizeof(adv_types) / sizeof(adv_types[0])) {
		t_str(&fields->kind, adv_types[adv_type]);
	} else {
		t_str(&fields->kind, "ADV 0x");
		t_x(&fields->kind, adv_type, 1U);
	}
	fields->random = (header0 & 0x40U) != 0U ? 1U : 0U;
	if ((adv_type == 0U || adv_type == 2U || adv_type == 4U || adv_type == 6U) &&
	    payload_len >= 6U) {
		t_mac(&fields->src, payload, 6U);
		ad(payload + 6U, payload_len - 6U, &fields->info);
	} else if ((adv_type == 1U || adv_type == 3U) && payload_len >= 12U) {
		t_mac(&fields->src, payload, 6U);
		t_mac(&fields->dst, payload + 6U, 6U);
	} else if (adv_type == 5U && payload_len >= 34U) {
		struct rd prd = {payload, payload_len, false};
		const uint32_t caa = u32(&prd, 12);
		const double interval = u16(&prd, 22) * 1.25;

		t_mac(&fields->src, payload, 6U);
		t_mac(&fields->dst, payload + 6U, 6U);
		t_clear(&fields->info);
		t_fmt(&fields->info, "AA %08x %g ms", (unsigned int)caa, interval);
	} else if (adv_type == 7U && payload_len >= 2U) {
		ble_ext(payload, payload_len, fields);
	}
	return true;
}

/* ---- IEEE 802.15.4 ---- */

/* _wpan_addr(): the address of a mode at k, and where the next field starts; false past the end. */
static bool wpan_addr(struct rd *mac_reader, size_t *k, uint32_t mode, struct zsdr_pcap_text *out)
{
	t_clear(out);
	if (mode == 2U) {
		const uint32_t short_addr = u8(mac_reader, *k) | (u8(mac_reader, *k + 1U) << 8);

		if (mac_reader->bad) {
			return false;
		}
		t_x(out, short_addr, 4U);
		*k += 2U;
	} else if (mode == 3U) {
		uint8_t ext_addr[8];

		for (int j = 7; j >= 0; j--) {
			ext_addr[7 - j] = (uint8_t)u8(mac_reader, *k + (size_t)j);
			if (mac_reader->bad) {
				return false;
			}
		}
		t_hex(out, ext_addr, 8U);
		*k += 8U;
	}
	return true;
}

/* Header IEs: only the channel IE (type 3) is shown; false when the header is cut off. */
static bool wpan_header_ies(struct rd *reader, uint32_t hlen, struct zsdr_pcap_fields *fields)
{
	size_t k = 4;

	while (k + 4U <= hlen) {
		const uint32_t ie_type = u16(reader, k), ie_len = u16(reader, k + 2U);

		if (reader->bad) {
			return false;
		}
		if (ie_type == 3U && ie_len >= 2U) {
			const uint32_t channel_no = u16(reader, k + 4U);

			if (reader->bad) {
				return false;
			}
			t_clear(&fields->channel);
			t_u(&fields->channel, channel_no);
		}
		k += 4U + (ie_len + 3U) / 4U * 4U;
	}
	return true;
}

/* A PAN id at k as hex text, and where the next field starts; false past the end. */
static bool wpan_pan(struct rd *mac_reader, size_t *k, struct zsdr_pcap_text *out)
{
	const uint32_t pan_id = u8(mac_reader, *k) | (u8(mac_reader, *k + 1U) << 8);

	if (mac_reader->bad) {
		return false;
	}
	t_x(out, pan_id, 4U);
	*k += 2U;
	return true;
}

/* "pan:addr" (or just the address without a PAN) into one endpoint field, when there is an address.
 */
static void wpan_endpoint(struct zsdr_pcap_text *field, const struct zsdr_pcap_text *pan,
			  const struct zsdr_pcap_text *addr)
{
	if (addr->len == 0U) {
		return;
	}
	t_clear(field);
	if (pan->len != 0U) {
		t_add(field, pan->s, pan->len);
		t_str(field, ":");
	}
	t_add(field, addr->s, addr->len);
}

/* The command name of a MAC command frame (no security) as the kind. */
static void wpan_command(const struct rd *mac_reader, size_t k, uint32_t fcf, uint32_t frame_type,
			 struct zsdr_pcap_fields *fields)
{
	if (frame_type == 3U && (fcf & 0x08U) == 0U && (long)k < (long)mac_reader->len - 2L) {
		const uint32_t command_id = mac_reader->p[k];
		const char *command_name =
			lookup(wpan_cmds, sizeof(wpan_cmds) / sizeof(wpan_cmds[0]), command_id);

		t_clear(&fields->kind);
		if (command_name != NULL) {
			t_str(&fields->kind, command_name);
		} else {
			t_str(&fields->kind, "Cmd 0x");
			t_x(&fields->kind, command_id, 2U);
		}
	}
}

static bool wpan(struct rd *reader, struct zsdr_pcap_fields *fields)
{
	const uint32_t hlen = u16(reader, 2);
	struct zsdr_pcap_text dpan = {0}, span_ = {0}, dst = {0}, src = {0};
	struct rd mac_reader;
	uint32_t fcf, frame_type, ver, dmode, smode;
	size_t k = 4;
	bool seq_on = false;
	uint32_t seq = 0;

	if (reader->bad || !wpan_header_ies(reader, hlen, fields)) {
		return false;
	}
	mac_reader.p = &reader->p[hlen < reader->len ? hlen : reader->len];
	mac_reader.len = hlen < reader->len ? reader->len - hlen : 0U;
	mac_reader.bad = false;
	t_clear(&fields->phy);
	t_str(&fields->phy, "O-QPSK");
	fields->length = (uint32_t)mac_reader.len;
	fcf = u8(&mac_reader, 0) | (u8(&mac_reader, 1) << 8);
	if (mac_reader.bad) {
		return false;
	}
	frame_type = fcf & 7U;
	t_clear(&fields->kind);
	t_str(&fields->kind, wpan_types[frame_type]);
	ver = (fcf >> 12) & 3U;
	dmode = (fcf >> 10) & 3U;
	smode = (fcf >> 14) & 3U;
	k = 2;
	if (!(ver == 2U && (fcf & 0x100U) != 0U)) {
		seq = u8(&mac_reader, 2);
		if (mac_reader.bad) {
			return false;
		}
		seq_on = true;
		k = 3;
	}
	if (dmode != 0U && !wpan_pan(&mac_reader, &k, &dpan)) {
		return false;
	}
	if (!wpan_addr(&mac_reader, &k, dmode, &dst)) {
		return false;
	}
	if (smode != 0U) {
		if ((fcf & 0x40U) != 0U) {
			t_set(&span_, &dpan);
		} else if (!wpan_pan(&mac_reader, &k, &span_)) {
			return false;
		}
	}
	if (!wpan_addr(&mac_reader, &k, smode, &src)) {
		return false;
	}
	wpan_endpoint(&fields->src, &span_, &src);
	wpan_endpoint(&fields->dst, &dpan, &dst);
	wpan_command(&mac_reader, k, fcf, frame_type, fields);
	t_clear(&fields->info);
	if (seq_on) {
		t_str(&fields->info, "#");
		t_u(&fields->info, seq);
	}
	if ((fcf & 0x20U) != 0U) {
		t_str(&fields->info, fields->info.len != 0U ? " ack?" : "ack?");
	}
	if ((fcf & 0x08U) != 0U) {
		t_str(&fields->info, fields->info.len != 0U ? " sec" : "sec");
	}
	if ((fcf & 0x10U) != 0U) {
		t_str(&fields->info, fields->info.len != 0U ? " pending" : "pending");
	}
	return true;
}

/* ---- burst records ---- */

static bool burst(struct rd *reader, struct zsdr_pcap_fields *fields)
{
	uint32_t flags, bandwidth, rate, dev, mod, nbits;

	if (reader->len < BURST_HDR_LEN) {
		return false;
	}
	flags = u16(reader, 2);
	bandwidth = u32(reader, 16);
	rate = u32(reader, 24);
	dev = u32(reader, 28);
	mod = u8(reader, 32);
	nbits = u32(reader, 48);
	t_clear(&fields->phy);
	t_str(&fields->phy,
	      mod < sizeof(modulations) / sizeof(modulations[0]) ? modulations[mod] : "?");
	t_set(&fields->kind, &fields->phy);
	fields->length = (uint32_t)(((uint64_t)nbits + 7U) / 8U);
	if ((flags & BF_SKIPPED) != 0U) {
		t_clear(&fields->kind);
		t_str(&fields->kind, "?");
	}
	t_clear(&fields->info);
	t_clear(&fields->src);
	if (rate != 0U) {
		t_eng(&fields->info, rate, "Bd", true);
		t_add(&fields->src, fields->kind.s, fields->kind.len);
		t_str(&fields->src, " ");
		t_eng(&fields->src, rate, "Bd", false);
	} else {
		t_set(&fields->src, &fields->kind);
	}
	if (bandwidth != 0U) {
		t_str(&fields->info, fields->info.len != 0U ? " bw " : "bw ");
		t_eng(&fields->info, bandwidth, "Hz", true);
	}
	if (dev != 0U) {
		t_str(&fields->info, fields->info.len != 0U ? " dev " : "dev ");
		t_eng(&fields->info, dev, "Hz", true);
	}
	if (nbits != 0U) {
		t_str(&fields->info, fields->info.len != 0U ? " " : "");
		t_u(&fields->info, nbits);
		t_str(&fields->info, " bits");
	}
	if ((flags & BF_SKIPPED) != 0U) {
		t_str(&fields->info, fields->info.len != 0U ? " not analysed" : "not analysed");
	}
	return true;
}

void zsdr_pcap_dissect(uint32_t iface, const uint8_t *rec, size_t len,
		       struct zsdr_pcap_fields *fields)
{
	struct rd reader = {rec, len, false};
	bool good;

	t_clear(&fields->channel);
	t_clear(&fields->phy);
	t_clear(&fields->kind);
	t_clear(&fields->src);
	t_clear(&fields->dst);
	t_clear(&fields->info);
	fields->length = 0U;
	fields->ok = -1;
	fields->random = 0U;
	switch (iface) {
	case IF_BLE:
		good = ble(&reader, fields);
		break;
	case IF_WPAN:
		good = wpan(&reader, fields);
		break;
	case IF_BURST:
		good = burst(&reader, fields);
		break;
	default:
		good = false;
		break;
	}
	if (!good) {
		t_clear(&fields->kind);
		t_str(&fields->kind, "malformed");
	}
}
