/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit test of the osmosdr request core (zsdr_req.h): the caps and fake ops of the S3, the S31 and
 * the serial backend, every OUT and IN request of the survey against each, and zsdr_lo_split.
 * The expectations are written out by hand from what the backends do today.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <zsdr/zsdr_req_cal.h>
#include <zsdr/zsdr_dev.h>
#include <zsdr/zsdr_req.h>

#define E_ (-EINVAL)
#define N_ (-ENOTSUP)

/* SER: serial over SDIO with paced (2 MS/s over 8); SERNP: serial without CONFIG_ZSDR_PACED. */
enum prof { S3, S31, SER, SERNP, NPROF };

enum op {
	O_NONE, O_RESET, O_MODE, O_FREQ, O_RATE, O_RXG, O_TXG, O_BW, O_FMT, O_CORR, O_OPT, O_DG,
	O_CALB, O_OUTX, O_INX,
};

/* What the fakes saw. */
static struct {
	enum op op;
	int64_t arg;
	int n;
	int calb_ret;
	/* What every plain op returns, and the order of the calls into the fakes. */
	int op_ret;
	int seq, calb_seq, cal_seq;
	int cal_ret, cal_calls;
	uint16_t cal_op;
	size_t cal_len;
	int temp_ret;
	int16_t temp_dc;
} rec;

static int note(enum op op, int64_t arg)
{
	rec.op = op;
	rec.arg = arg;
	rec.n++;
	return rec.op_ret;
}

static int f_reset(void *c) { return note(O_RESET, 0); }
static int f_mode(void *c, uint16_t v) { return note(O_MODE, v); }
static int f_freq(void *c, uint64_t v) { return note(O_FREQ, (int64_t)v); }
static int f_rate(void *c, uint32_t v) { return note(O_RATE, v); }
static int f_rxg(void *c, uint16_t v) { return note(O_RXG, v); }
static int f_txg(void *c, uint16_t v) { return note(O_TXG, v); }
static int f_bw(void *c, uint32_t v) { return note(O_BW, v); }
static int f_fmt(void *c, uint8_t v) { return note(O_FMT, v); }
static int f_corr(void *c, int32_t v) { return note(O_CORR, v); }
static int f_opt(void *c, uint32_t v) { return note(O_OPT, v); }
static int f_dg(void *c, uint16_t v) { return note(O_DG, v); }

static int f_calb(void *c)
{
	(void)note(O_CALB, 0);
	rec.calb_seq = ++rec.seq;
	return rec.calb_ret;
}

static void f_state(void *c, struct zsdr_state *st)
{
	/* The core hands over a zeroed struct. */
	zassert_equal(st->mode, 0U);
	zassert_equal(st->status, 0U);
	st->mode = 1;
	st->bits = 8;
	st->freq_hz = 0x1122334455667788ULL;
	st->status = 0x55;
}

static const struct zsdr_proto_stats stats_now = {.rx_samples = 0x0102030405060708ULL,
					    .tx_queued_max = 0xa5a5a5a5U};

static const struct zsdr_proto_stats *f_stats(void *c)
{
	return &stats_now;
}

static int f_outx(void *c, uint8_t req, uint16_t v, const uint8_t *d, uint16_t len)
{
	note(O_OUTX, ((int64_t)req << 32) | ((int64_t)v << 8) | len);
	return 55;
}

static int f_inx(void *c, uint8_t req, uint16_t v, uint8_t *buf, uint16_t max)
{
	note(O_INX, ((int64_t)req << 32) | ((int64_t)v << 8) | max);
	return 66;
}

/* Fakes of what the core takes from the library. */
int zsdr_get_temp_dc(int16_t *dc)
{
	*dc = rec.temp_dc;
	return rec.temp_ret;
}

int zsdr_cal_get(uint8_t *buf, size_t max)
{
	memset(buf, 0xc3, MIN(max, 3U));
	return (int)MIN(max, 3U);
}

int zsdr_cal_set(uint16_t op, const uint8_t *data, size_t len)
{
	rec.cal_calls++;
	rec.cal_seq = ++rec.seq;
	rec.cal_op = op;
	rec.cal_len = len;
	return rec.cal_ret;
}

/* S3: sdr.c. Offset tuning only, no calibration, no drain, the ladder 500 kS/s over 6. */
static const struct zsdr_req_caps caps_s3 = {
	.rate_max_hz = 500000U, .rate_count = 6U,
	.rx_gain_max = 82U, .tx_gain_max = 15U,
	.firmware = "zsdr osmosdr 0.1",
	.modes = BIT(ZSDR_MODE_OFF) | BIT(ZSDR_MODE_RX) | BIT(ZSDR_MODE_TX) |
		 BIT(ZSDR_MODE_TEST_IN) | BIT(ZSDR_MODE_TEST_OUT),
	.mode_drain = false,
	.formats = BIT(4) | BIT(8) | BIT(16),
	.options_mask = ZSDR_OPT_OFFSET_TUNING,
};
static const struct zsdr_req_ops ops_s3 = {
	.reset = f_reset, .set_mode = f_mode, .set_freq = f_freq, .set_rate = f_rate,
	.set_rx_gain = f_rxg, .set_tx_gain = f_txg, .set_bandwidth = f_bw, .set_format = f_fmt,
	.set_freq_corr = f_corr, .set_options = f_opt, .set_dgain = f_dg,
	.get_state = f_state, .get_stats = f_stats,
};

/* S31: hs/main.c. Rate list, RX only, 8 bit, no tx gain, options or digital gain. */
static const uint32_t rates31[] = {20000000U, 16000000U, 10000000U, 8000000U, 5000000U,
				   4000000U, 3200000U, 2500000U, 2000000U};
static const struct zsdr_req_caps caps_s31 = {
	.rate_max_hz = 20000000U, .rate_count = 3U,
	.rate_list = rates31, .rate_list_n = ARRAY_SIZE(rates31),
	.rx_gain_max = 76U,
	.info_freq_min_hz = 2200000000ULL, .info_freq_max_hz = 2900000000ULL,
	.firmware = "osmosdr_hs test",
	.modes = BIT(ZSDR_MODE_OFF) | BIT(ZSDR_MODE_RX),
	.mode_drain = true,
	.formats = BIT(8),
	.freq_corr_max_ppb = 50000,
};
static const struct zsdr_req_ops ops_s31 = {
	.reset = f_reset, .set_mode = f_mode, .set_freq = f_freq, .set_rate = f_rate,
	.set_rx_gain = f_rxg, .set_bandwidth = f_bw, .set_freq_corr = f_corr, .cal_begin = f_calb,
	.get_state = f_state, .get_stats = f_stats,
};

/* Serial: serial/main.c over SDIO with paced, trigger and gapless on (2 MS/s over 8). */
static const struct zsdr_req_caps caps_ser = {
	.rate_max_hz = 2000000U, .rate_count = 8U,
	.rx_gain_max = 70U, .tx_gain_max = 15U,
	.firmware = "osmosdr_serial test",
	.modes = BIT(ZSDR_MODE_OFF) | BIT(ZSDR_MODE_RX) | BIT(ZSDR_MODE_TX) |
		 BIT(ZSDR_MODE_TRIGGER) | BIT(ZSDR_MODE_GAPLESS),
	.mode_drain = true,
	.formats = BIT(8) | BIT(16),
};
static const struct zsdr_req_ops ops_ser = {
	.reset = f_reset, .set_mode = f_mode, .set_freq = f_freq, .set_rate = f_rate,
	.set_rx_gain = f_rxg, .set_tx_gain = f_txg, .set_bandwidth = f_bw, .set_format = f_fmt,
	.set_freq_corr = f_corr, .set_dgain = f_dg, .cal_begin = f_calb,
	.get_state = f_state, .get_stats = f_stats, .out_other = f_outx, .in_other = f_inx,
};

/* Serial without the paced receiver: no transmit, 2 MS/s over 5, the tx gain op still there. */
static const struct zsdr_req_caps caps_sernp = {
	.rate_max_hz = 2000000U, .rate_count = 5U,
	.rx_gain_max = 70U, .tx_gain_max = 0U,
	.firmware = "osmosdr_serial np",
	.modes = BIT(ZSDR_MODE_OFF) | BIT(ZSDR_MODE_RX) | BIT(ZSDR_MODE_TRIGGER) |
		 BIT(ZSDR_MODE_GAPLESS),
	.mode_drain = true,
	.formats = BIT(8) | BIT(16),
};

static const struct zsdr_req_ctx reqs[NPROF] = {
	[S3] = {&ops_s3, &caps_s3, &rec},
	[S31] = {&ops_s31, &caps_s31, &rec},
	[SER] = {&ops_ser, &caps_ser, &rec},
	[SERNP] = {&ops_ser, &caps_sernp, &rec},
};
static const char *const pname[NPROF] = {"s3", "s31", "serial", "serial-np"};

static void before(void *f)
{
	memset(&rec, 0, sizeof(rec));
}

ZTEST_SUITE(zsdr_req, NULL, NULL, before, NULL, NULL);

struct exp {
	int ret;
	enum op op;
	int64_t arg;
};

#define X(r, o, a) ((struct exp){(r), (o), (a)})
#define NOP(r) ((struct exp){(r), O_NONE, 0})

/* One OUT request: data is the little endian value in len bytes (zero padded past 8). */
static void out_chk(enum prof p, uint8_t req, uint16_t value, uint64_t dval, uint16_t len,
		    struct exp e, int line)
{
	uint8_t d[12] = {0};
	int ret;

	memset(&rec, 0, sizeof(rec));
	for (int k = 0; k < 8 && k < (int)sizeof(d); k++) {
		d[k] = (uint8_t)(dval >> (8 * k));
	}
	ret = zsdr_req_out(&reqs[p], req, value, d, len);
	zassert_equal(ret, e.ret, "%s line %d req %u value %u: ret %d want %d", pname[p], line, req,
		      value, ret, e.ret);
	zassert_equal(rec.op, e.op, "%s line %d req %u value %u: op %d want %d", pname[p], line,
		      req, value, rec.op, e.op);
	zassert_equal(rec.n, e.op == O_NONE ? 0 : 1, "%s line %d: %d ops", pname[p], line, rec.n);
	if (e.op != O_NONE) {
		zassert_equal(rec.arg, e.arg, "%s line %d req %u value %u: arg %lld want %lld",
			      pname[p], line, req, value, (long long)rec.arg, (long long)e.arg);
	}
}

/* out_chk that keeps rec.op_ret (the fakes' return) in force. */
static void out_chk_keep(enum prof p, uint8_t req, uint16_t value, uint64_t dval, uint16_t len,
			 struct exp e)
{
	int ret_keep = rec.op_ret;

	memset(&rec, 0, sizeof(rec));
	rec.op_ret = ret_keep;
	uint8_t d[12] = {0};

	for (int k = 0; k < 8; k++) {
		d[k] = (uint8_t)(dval >> (8 * k));
	}
	zassert_equal(zsdr_req_out(&reqs[p], req, value, d, len), e.ret, "%s req %u", pname[p], req);
	zassert_equal(rec.op, e.op, "%s req %u", pname[p], req);
	zassert_equal(rec.arg, e.arg, "%s req %u", pname[p], req);
}

/* The same request on all three, expectations s3, s31, serial. */
#define OUT3(req, value, dval, len, e3, e31, es)                                           \
	do {                                                                               \
		out_chk(S3, req, value, dval, len, e3, __LINE__);                          \
		out_chk(S31, req, value, dval, len, e31, __LINE__);                        \
		out_chk(SER, req, value, dval, len, es, __LINE__);                         \
	} while (0)

ZTEST(zsdr_req, test_reset)
{
	OUT3(ZSDR_REQ_RESET, 0, 0, 0, X(0, O_RESET, 0), X(0, O_RESET, 0), X(0, O_RESET, 0));
}

ZTEST(zsdr_req, test_mode)
{
	const uint16_t drain = ZSDR_MODE_F_DRAIN;

	OUT3(ZSDR_REQ_SET_MODE, ZSDR_MODE_OFF, 0, 0, X(0, O_MODE, 0), X(0, O_MODE, 0),
	     X(0, O_MODE, 0));
	OUT3(ZSDR_REQ_SET_MODE, ZSDR_MODE_RX, 0, 0, X(0, O_MODE, 1), X(0, O_MODE, 1),
	     X(0, O_MODE, 1));
	OUT3(ZSDR_REQ_SET_MODE, ZSDR_MODE_TX, 0, 0, X(0, O_MODE, 2), NOP(N_), X(0, O_MODE, 2));
	OUT3(ZSDR_REQ_SET_MODE, ZSDR_MODE_TRIGGER, 0, 0, NOP(N_), NOP(N_), X(0, O_MODE, 3));
	OUT3(ZSDR_REQ_SET_MODE, ZSDR_MODE_GAPLESS, 0, 0, NOP(N_), NOP(N_), X(0, O_MODE, 4));
	OUT3(ZSDR_REQ_SET_MODE, ZSDR_MODE_TEST_IN, 0, 0, X(0, O_MODE, 0x10), NOP(N_), NOP(N_));
	OUT3(ZSDR_REQ_SET_MODE, ZSDR_MODE_TEST_OUT, 0, 0, X(0, O_MODE, 0x11), NOP(N_), NOP(N_));
	/* F_DRAIN: the S3 refuses it, the others take OFF. */
	OUT3(ZSDR_REQ_SET_MODE, ZSDR_MODE_OFF | drain, 0, 0, NOP(N_), X(0, O_MODE, 0),
	     X(0, O_MODE, 0));
	OUT3(ZSDR_REQ_SET_MODE, ZSDR_MODE_RX | drain, 0, 0, NOP(N_), NOP(N_), NOP(N_));
	OUT3(ZSDR_REQ_SET_MODE, ZSDR_MODE_TX | drain, 0, 0, NOP(N_), NOP(N_), NOP(N_));
	OUT3(ZSDR_REQ_SET_MODE, 5, 0, 0, NOP(N_), NOP(N_), NOP(N_));
	OUT3(ZSDR_REQ_SET_MODE, 0x20, 0, 0, NOP(N_), NOP(N_), NOP(N_));
	OUT3(ZSDR_REQ_SET_MODE, 0xffff, 0, 0, NOP(N_), NOP(N_), NOP(N_));
}

ZTEST(zsdr_req, test_freq)
{
	const uint64_t ok[] = {100000000ULL, 2412000000ULL, 6000000000ULL};
	const uint64_t bad[] = {99999999ULL, 0ULL, 6000000001ULL, 0xffffffffffffffffULL};

	for (size_t k = 0; k < ARRAY_SIZE(ok); k++) {
		struct exp e = X(0, O_FREQ, (int64_t)ok[k]);

		OUT3(ZSDR_REQ_SET_FREQ, 0, ok[k], 8, e, e, e);
		/* Any other length, whatever the value. */
		OUT3(ZSDR_REQ_SET_FREQ, 0, ok[k], 7, NOP(E_), NOP(E_), NOP(E_));
		OUT3(ZSDR_REQ_SET_FREQ, 0, ok[k], 9, NOP(E_), NOP(E_), NOP(E_));
		OUT3(ZSDR_REQ_SET_FREQ, 0, ok[k], 0, NOP(E_), NOP(E_), NOP(E_));
	}
	for (size_t k = 0; k < ARRAY_SIZE(bad); k++) {
		OUT3(ZSDR_REQ_SET_FREQ, 0, bad[k], 8, NOP(E_), NOP(E_), NOP(E_));
	}
}

ZTEST(zsdr_req, test_rate)
{
	/*
	 * S3: 500 kS/s over 6; S31: the list, the edge between 20 and 16 MS/s at 17888543.8;
	 * serial: 2 MS/s over 8.
	 */
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 353554, 4, X(0, O_RATE, 500000), X(0, O_RATE, 2000000),
	     X(0, O_RATE, 500000));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 353553, 4, X(0, O_RATE, 250000), X(0, O_RATE, 2000000),
	     X(0, O_RATE, 250000));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 17888544, 4, X(0, O_RATE, 500000),
	     X(0, O_RATE, 20000000), X(0, O_RATE, 2000000));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 17888543, 4, X(0, O_RATE, 500000),
	     X(0, O_RATE, 16000000), X(0, O_RATE, 2000000));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 1000000, 4, X(0, O_RATE, 500000), X(0, O_RATE, 2000000),
	     X(0, O_RATE, 1000000));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 0, 4, X(0, O_RATE, 15625), X(0, O_RATE, 2000000),
	     X(0, O_RATE, 15625));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 1, 4, X(0, O_RATE, 15625), X(0, O_RATE, 2000000),
	     X(0, O_RATE, 15625));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, UINT32_MAX, 4, X(0, O_RATE, 500000),
	     X(0, O_RATE, 20000000), X(0, O_RATE, 2000000));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 3200000, 4, X(0, O_RATE, 500000),
	     X(0, O_RATE, 3200000), X(0, O_RATE, 2000000));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 8944272, 4, X(0, O_RATE, 500000),
	     X(0, O_RATE, 10000000), X(0, O_RATE, 2000000));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 8944271, 4, X(0, O_RATE, 500000),
	     X(0, O_RATE, 8000000), X(0, O_RATE, 2000000));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 250000, 3, NOP(E_), NOP(E_), NOP(E_));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 250000, 5, NOP(E_), NOP(E_), NOP(E_));
	OUT3(ZSDR_REQ_SET_SAMPLE_RATE, 0, 250000, 0, NOP(E_), NOP(E_), NOP(E_));
}

ZTEST(zsdr_req, test_gains)
{
	const uint16_t rxmax[NPROF] = {82, 76, 70, 70};

	for (int p = 0; p < NPROF; p++) {
		uint16_t m = rxmax[p];

		out_chk(p, ZSDR_REQ_SET_RX_GAIN, ZSDR_GAIN_AUTO, 0, 0, X(0, O_RXG, 0xffff), __LINE__);
		out_chk(p, ZSDR_REQ_SET_RX_GAIN, 0, 0, 0, X(0, O_RXG, 0), __LINE__);
		out_chk(p, ZSDR_REQ_SET_RX_GAIN, m, 0, 0, X(0, O_RXG, m), __LINE__);
		out_chk(p, ZSDR_REQ_SET_RX_GAIN, m + 1, 0, 0, NOP(E_), __LINE__);
		out_chk(p, ZSDR_REQ_SET_RX_GAIN, 0xfffe, 0, 0, NOP(E_), __LINE__);
	}
	/* Transmit gain: S3 and serial up to 15; the S31 takes 0 silently and refuses the rest. */
	for (int p = S3; p < NPROF; p += 2) {
		out_chk(p, ZSDR_REQ_SET_TX_GAIN, 0, 0, 0, X(0, O_TXG, 0), __LINE__);
		out_chk(p, ZSDR_REQ_SET_TX_GAIN, 15, 0, 0, X(0, O_TXG, 15), __LINE__);
		out_chk(p, ZSDR_REQ_SET_TX_GAIN, 16, 0, 0, NOP(E_), __LINE__);
		out_chk(p, ZSDR_REQ_SET_TX_GAIN, ZSDR_GAIN_AUTO, 0, 0, NOP(E_), __LINE__);
	}
	out_chk(S31, ZSDR_REQ_SET_TX_GAIN, 0, 0, 0, NOP(0), __LINE__);
	out_chk(S31, ZSDR_REQ_SET_TX_GAIN, 1, 0, 0, NOP(N_), __LINE__);
	out_chk(S31, ZSDR_REQ_SET_TX_GAIN, 15, 0, 0, NOP(N_), __LINE__);
	out_chk(S31, ZSDR_REQ_SET_TX_GAIN, 0xffff, 0, 0, NOP(N_), __LINE__);
}

ZTEST(zsdr_req, test_bandwidth)
{
	OUT3(ZSDR_REQ_SET_BANDWIDTH, 0, 0, 4, X(0, O_BW, 0), X(0, O_BW, 0), X(0, O_BW, 0));
	OUT3(ZSDR_REQ_SET_BANDWIDTH, 0, 8000000, 4, X(0, O_BW, 8000000), X(0, O_BW, 8000000),
	     X(0, O_BW, 8000000));
	OUT3(ZSDR_REQ_SET_BANDWIDTH, 0, 0xffffffffU, 4, X(0, O_BW, 0xffffffffLL),
	     X(0, O_BW, 0xffffffffLL), X(0, O_BW, 0xffffffffLL));
	OUT3(ZSDR_REQ_SET_BANDWIDTH, 0, 1000, 3, NOP(E_), NOP(E_), NOP(E_));
	OUT3(ZSDR_REQ_SET_BANDWIDTH, 0, 1000, 5, NOP(E_), NOP(E_), NOP(E_));
	OUT3(ZSDR_REQ_SET_BANDWIDTH, 0, 1000, 0, NOP(E_), NOP(E_), NOP(E_));
}

ZTEST(zsdr_req, test_format)
{
	/*
	 * The S31 has no op: 8 is accepted, anything else refused (E here, N today: a stall either
	 * way).
	 */
	OUT3(ZSDR_REQ_SET_FORMAT, 4, 0, 0, X(0, O_FMT, 4), NOP(E_), NOP(E_));
	OUT3(ZSDR_REQ_SET_FORMAT, 8, 0, 0, X(0, O_FMT, 8), NOP(0), X(0, O_FMT, 8));
	OUT3(ZSDR_REQ_SET_FORMAT, 16, 0, 0, X(0, O_FMT, 16), NOP(E_), X(0, O_FMT, 16));
	OUT3(ZSDR_REQ_SET_FORMAT, 0, 0, 0, NOP(E_), NOP(E_), NOP(E_));
	OUT3(ZSDR_REQ_SET_FORMAT, 12, 0, 0, NOP(E_), NOP(E_), NOP(E_));
	OUT3(ZSDR_REQ_SET_FORMAT, 32, 0, 0, NOP(E_), NOP(E_), NOP(E_));
	OUT3(ZSDR_REQ_SET_FORMAT, 0x108, 0, 0, NOP(E_), NOP(E_), NOP(E_));
	OUT3(ZSDR_REQ_SET_FORMAT, 0x8000, 0, 0, NOP(E_), NOP(E_), NOP(E_));
}

ZTEST(zsdr_req, test_freq_corr)
{
	const int32_t v[] = {0, 1, -1, 50000, -50000, 50001, -50001, INT32_MAX, INT32_MIN};

	for (size_t k = 0; k < ARRAY_SIZE(v); k++) {
		struct exp e = X(0, O_CORR, v[k]);
		bool out = v[k] > 50000 || v[k] < -50000;

		/* Only the S31 limits it. */
		OUT3(ZSDR_REQ_SET_FREQ_CORR, 0, (uint32_t)v[k], 4, e, out ? NOP(E_) : e,
		     e);
		OUT3(ZSDR_REQ_SET_FREQ_CORR, 0, (uint32_t)v[k], 3, NOP(E_), NOP(E_), NOP(E_));
		OUT3(ZSDR_REQ_SET_FREQ_CORR, 0, (uint32_t)v[k], 5, NOP(E_), NOP(E_), NOP(E_));
	}
}

ZTEST(zsdr_req, test_options)
{
	/* The S3 keeps offset tuning; S31 and serial accept and keep nothing. */
	OUT3(ZSDR_REQ_SET_OPTIONS, 0xffff, 0, 0, X(0, O_OPT, 1), NOP(0), NOP(0));
	OUT3(ZSDR_REQ_SET_OPTIONS, 1, 0, 0, X(0, O_OPT, 1), NOP(0), NOP(0));
	OUT3(ZSDR_REQ_SET_OPTIONS, 0, 0, 0, X(0, O_OPT, 0), NOP(0), NOP(0));
	OUT3(ZSDR_REQ_SET_OPTIONS, 0xfffe, 0, 0, X(0, O_OPT, 0), NOP(0), NOP(0));
}

ZTEST(zsdr_req, test_dgain)
{
	/* S3 and serial: default or 0 to 42 in steps of 6. The S31 takes the default and 0 only. */
	const uint16_t good[] = {ZSDR_DGAIN_DEFAULT, 0, 6, 24, 42};
	const uint16_t bad[] = {1, 7, 43, 48, 0xfffe};

	for (size_t k = 0; k < ARRAY_SIZE(good); k++) {
		struct exp e = X(0, O_DG, good[k]);
		bool s31 = good[k] == ZSDR_DGAIN_DEFAULT || good[k] == 0;

		OUT3(ZSDR_REQ_SET_DIGITAL_GAIN, good[k], 0, 0, e, s31 ? NOP(0) :
		     NOP(N_), e);
	}
	for (size_t k = 0; k < ARRAY_SIZE(bad); k++) {
		OUT3(ZSDR_REQ_SET_DIGITAL_GAIN, bad[k], 0, 0, NOP(E_), NOP(N_), NOP(E_));
	}
}

ZTEST(zsdr_req, test_cal_set)
{
	uint8_t d[8] = {1, 2, 3};

	/* The S3 has no calibration: refused, zsdr_cal_set not asked. */
	zassert_equal(zsdr_req_out(&reqs[S3], ZSDR_REQ_SET_CAL, ZSDR_CAL_SET, d, 4), N_);
	zassert_equal(rec.cal_calls, 0);
	zassert_equal(rec.n, 0);
	for (int p = S31; p < NPROF; p++) {
		memset(&rec, 0, sizeof(rec));
		rec.cal_ret = -ERANGE;
		/* cal_begin first, then zsdr_cal_set's result as it is. */
		zassert_equal(zsdr_req_out(&reqs[p], ZSDR_REQ_SET_CAL, ZSDR_CAL_SET, d, 4), -ERANGE);
		zassert_equal(rec.op, O_CALB);
		zassert_equal(rec.cal_calls, 1);
		/* cal_begin first, zsdr_cal_set after it. */
		zassert_equal(rec.calb_seq, 1);
		zassert_equal(rec.cal_seq, 2);
		zassert_equal(rec.cal_op, ZSDR_CAL_SET);
		zassert_equal(rec.cal_len, 4U);
		rec.cal_ret = 0;
		zassert_equal(zsdr_req_out(&reqs[p], ZSDR_REQ_SET_CAL, ZSDR_CAL_CLEAR, d, 0), 0);
		zassert_equal(rec.cal_calls, 2);
		zassert_equal(rec.cal_op, ZSDR_CAL_CLEAR);
		zassert_equal(rec.cal_len, 0U);
		/* Core contract (no backend's cal_begin refuses today): a refusing cal_begin ends it. */
		rec.calb_ret = -EBUSY;
		zassert_equal(zsdr_req_out(&reqs[p], ZSDR_REQ_SET_CAL, ZSDR_CAL_SET, d, 4), -EBUSY);
		zassert_equal(rec.cal_calls, 2);
	}
}

ZTEST(zsdr_req, test_out_other)
{
	/*
	 * Unknown to the core go to out_other: SET_TRIGGER, CAPTURE_BURST, FW_* of the serial
	 * backend, which has one. The S3 and S31 have none (N), as today. The serial reply 55 is
	 * the fake's: the core hands the op's return on.
	 */
	const uint8_t other[] = {ZSDR_REQ_CAPTURE_BURST, ZSDR_REQ_SET_TRIGGER,
				 ZSDR_REQ_SET_GAPLESS, ZSDR_REQ_SET_CHANNELIZER,
				 ZSDR_REQ_SET_LINK_BAUD, ZSDR_REQ_FW_WRITE, 0x00, 0x7f, 0xff};
	uint8_t d[4] = {0};

	for (size_t k = 0; k < ARRAY_SIZE(other); k++) {
		int64_t arg = ((int64_t)other[k] << 32) | (3 << 8) | 4;

		out_chk(S3, other[k], 3, 0, 4, NOP(N_), __LINE__);
		out_chk(S31, other[k], 3, 0, 4, NOP(N_), __LINE__);
		out_chk(SER, other[k], 3, 0, 4, X(55, O_OUTX, arg), __LINE__);
	}
	/* Core contract, not a backend's: an IN request number on the OUT side is out_other's. */
	zassert_equal(zsdr_req_out(&reqs[SER], ZSDR_REQ_GET_INFO, 0, d, 0), 55);
}

static void info_want(enum prof p, struct zsdr_info *i)
{
	switch (p) {
	case SERNP:
		zsdr_info_init(i, 2000000U, 5U, 70U, 0U, "osmosdr_serial np");
		break;
	case S3:
		zsdr_info_init(i, 500000U, 6U, 82U, 15U, "zsdr osmosdr 0.1");
		break;
	case S31:
		zsdr_info_init(i, 20000000U, 3U, 76U, 0U, "osmosdr_hs test");
		i->freq_min_hz = 2200000000ULL;
		i->freq_max_hz = 2900000000ULL;
		i->caps = ZSDR_CAP_RATE_LIST;
		break;
	default:
		zsdr_info_init(i, 2000000U, 8U, 70U, 15U, "osmosdr_serial test");
		break;
	}
}

ZTEST(zsdr_req, test_get_info)
{
	for (int p = 0; p < NPROF; p++) {
		struct zsdr_info want;
		uint8_t buf[sizeof(want) + 8];
		const uint16_t max[] = {0, 1, 7, sizeof(want) - 1U, sizeof(want), sizeof(want) + 8U};

		info_want(p, &want);
		for (size_t k = 0; k < ARRAY_SIZE(max); k++) {
			size_t n = MIN((size_t)max[k], sizeof(want));
			int ret;

			memset(buf, 0xee, sizeof(buf));
			ret = zsdr_req_in(&reqs[p], ZSDR_REQ_GET_INFO, 0, buf, max[k]);
			zassert_equal(ret, (int)n, "%s max %u: %d", pname[p], max[k], ret);
			zassert_mem_equal(buf, &want, n, "%s max %u", pname[p], max[k]);
			/* Nothing past the reply. */
			zassert_equal(buf[n], 0xee);
		}
	}
}

ZTEST(zsdr_req, test_get_rates)
{
	uint8_t buf[64];

	/* Only the S31 has a list. */
	zassert_equal(zsdr_req_in(&reqs[S3], ZSDR_REQ_GET_RATES, 0, buf, sizeof(buf)), N_);
	zassert_equal(zsdr_req_in(&reqs[SER], ZSDR_REQ_GET_RATES, 0, buf, sizeof(buf)), N_);
	memset(buf, 0xee, sizeof(buf));
	zassert_equal(zsdr_req_in(&reqs[S31], ZSDR_REQ_GET_RATES, 0, buf, 36), 36);
	for (int k = 0; k < 9; k++) {
		zassert_equal(sys_get_le32(buf + 4 * k), rates31[k]);
	}
	zassert_equal(buf[36], 0xee);
	memset(buf, 0xee, sizeof(buf));
	zassert_equal(zsdr_req_in(&reqs[S31], ZSDR_REQ_GET_RATES, 0, buf, 35), 32);
	zassert_equal(sys_get_le32(buf + 28), rates31[7]);
	zassert_equal(buf[32], 0xee);
	zassert_equal(zsdr_req_in(&reqs[S31], ZSDR_REQ_GET_RATES, 0, buf, 3), 0);
	zassert_equal(zsdr_req_in(&reqs[S31], ZSDR_REQ_GET_RATES, 0, buf, 0), 0);
	zassert_equal(zsdr_req_in(&reqs[S31], ZSDR_REQ_GET_RATES, 0, buf, 64), 36);
}

ZTEST(zsdr_req, test_get_state_stats)
{
	for (int p = 0; p < NPROF; p++) {
		uint8_t buf[sizeof(struct zsdr_proto_stats) + 4];
		struct zsdr_state st = {.mode = 1, .bits = 8, .freq_hz = 0x1122334455667788ULL,
					.status = 0x55};
		struct zsdr_proto_stats ss = {.rx_samples = 0x0102030405060708ULL,
					.tx_queued_max = 0xa5a5a5a5U};

		memset(buf, 0xee, sizeof(buf));
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_STATE, 0, buf, sizeof(buf)),
			      (int)sizeof(st));
		zassert_mem_equal(buf, &st, sizeof(st));
		zassert_equal(buf[sizeof(st)], 0xee);
		/* A reply cut at max, also before the status the old hosts do not read. */
		memset(buf, 0xee, sizeof(buf));
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_STATE, 0, buf, ZSDR_STATE_MIN_SIZE),
			      (int)ZSDR_STATE_MIN_SIZE);
		zassert_mem_equal(buf, &st, ZSDR_STATE_MIN_SIZE);
		zassert_equal(buf[ZSDR_STATE_MIN_SIZE], 0xee);
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_STATE, 0, buf, 0), 0);

		memset(buf, 0xee, sizeof(buf));
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_STATS, 0, buf, sizeof(buf)),
			      (int)sizeof(ss));
		zassert_mem_equal(buf, &ss, sizeof(ss));
		zassert_equal(buf[sizeof(ss)], 0xee);
		memset(buf, 0xee, sizeof(buf));
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_STATS, 0, buf, 10), 10);
		zassert_mem_equal(buf, &ss, 10);
		zassert_equal(buf[10], 0xee);
	}
}

ZTEST(zsdr_req, test_get_temp)
{
	for (int p = 0; p < NPROF; p++) {
		uint8_t buf[4];

		rec.temp_ret = 0;
		rec.temp_dc = -123;
		memset(buf, 0xee, sizeof(buf));
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_TEMP, 0, buf, 2), 2);
		zassert_equal(buf[0], (uint8_t)(-123 & 0xff));
		zassert_equal(buf[1], 0xff);
		memset(buf, 0xee, sizeof(buf));
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_TEMP, 0, buf, 4), 2);
		zassert_equal(buf[2], 0xee);
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_TEMP, 0, buf, 1), E_);
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_TEMP, 0, buf, 0), E_);
		/* The measurement's error wins, whatever max is. */
		rec.temp_ret = -EIO;
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_TEMP, 0, buf, 2), -EIO);
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_TEMP, 0, buf, 1), -EIO);
	}
}

ZTEST(zsdr_req, test_get_cal_and_other)
{
	uint8_t buf[8];

	for (int p = 0; p < NPROF; p++) {
		memset(buf, 0, sizeof(buf));
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_CAL, 0, buf, 8), 3);
		zassert_equal(zsdr_req_in(&reqs[p], ZSDR_REQ_GET_CAL, 0, buf, 2), 2);
	}
	/* Unknown IN requests: only the serial backend has in_other. */
	zassert_equal(zsdr_req_in(&reqs[S3], ZSDR_REQ_GET_GAPLESS_STATS, 0, buf, 8), N_);
	zassert_equal(zsdr_req_in(&reqs[S31], 0x7f, 0, buf, 8), N_);
	zassert_equal(zsdr_req_in(&reqs[SER], ZSDR_REQ_GET_GAPLESS_STATS, 9, buf, 8), 66);
	zassert_equal(rec.op, O_INX);
	zassert_equal(rec.arg, ((int64_t)ZSDR_REQ_GET_GAPLESS_STATS << 32) | (9 << 8) | 8);
	/* An OUT request on the IN side. */
	zassert_equal(zsdr_req_in(&reqs[S3], ZSDR_REQ_SET_FREQ, 0, buf, 8), N_);
}

static void lo_chk(uint64_t hz, int32_t ppb, uint32_t mhz, int32_t khz, int64_t corr)
{
	struct zsdr_lo_split s = {0};

	zsdr_lo_split(hz, ppb, &s);
	zassert_equal(s.mhz, mhz, "%llu %d: mhz %u want %u", (unsigned long long)hz, ppb, s.mhz,
		      mhz);
	zassert_equal(s.khz, khz, "%llu %d: khz %d want %d", (unsigned long long)hz, ppb, s.khz,
		      khz);
	zassert_equal(s.corr_hz, corr, "%llu %d: corr %lld want %lld", (unsigned long long)hz, ppb,
		      (long long)s.corr_hz, (long long)corr);
}

ZTEST(zsdr_req, test_lo_split)
{
	lo_chk(2412000000ULL, 0, 2412, 0, 0);
	/* A fast crystal: LO low by 24120 Hz, the correction added back is 24120. */
	lo_chk(2412000000ULL, 10000, 2412, -24, 24120);
	lo_chk(2412000000ULL, -10000, 2412, 24, -24120);
	lo_chk(6000000000ULL, 50000, 6000, -300, 300000);
	lo_chk(6000000000ULL, -50000, 6000, 300, -300000);
	lo_chk(100000000ULL, 0, 100, 0, 0);
	/* The kHz tie rounds away from zero; a hertz less does not. */
	lo_chk(2412000500ULL, 0, 2412, 1, 0);
	lo_chk(2411999500ULL, 0, 2412, -1, 0);
	lo_chk(2412000499ULL, 0, 2412, 0, 0);
	lo_chk(2411999501ULL, 0, 2412, 0, 0);
	/* The MHz tie rounds up, the rest then is -500 kHz. */
	lo_chk(100500000ULL, 0, 101, -500, 0);
	lo_chk(2412499999ULL, 0, 2412, 500, 0);
	/* Truncated correction: 2412000000 * 1 ppb = 2.412 Hz -> 2, and -2. */
	lo_chk(2412000000ULL, 1, 2412, 0, 2);
	lo_chk(2412000000ULL, -1, 2412, 0, -2);
}

ZTEST(zsdr_req, test_op_error_passes)
{
	/* An op's error comes back as it is (the S31's RX on a full-speed link: -ENOTSUP). */
	rec.op_ret = -ENOTSUP;
	out_chk_keep(S31, ZSDR_REQ_SET_MODE, ZSDR_MODE_RX, 0, 0, X(-ENOTSUP, O_MODE, 1));
	for (int p = 0; p < NPROF; p++) {
		out_chk_keep(p, ZSDR_REQ_SET_FREQ, 0, 2412000000ULL, 8,
			     X(-ENOTSUP, O_FREQ, 2412000000LL));
		out_chk_keep(p, ZSDR_REQ_RESET, 0, 0, 0, X(-ENOTSUP, O_RESET, 0));
		out_chk_keep(p, ZSDR_REQ_SET_RX_GAIN, 3, 0, 0, X(-ENOTSUP, O_RXG, 3));
	}
	rec.op_ret = -EBUSY;
	out_chk_keep(S3, ZSDR_REQ_SET_SAMPLE_RATE, 0, 500000, 4, X(-EBUSY, O_RATE, 500000));
	out_chk_keep(SER, ZSDR_REQ_SET_TX_GAIN, 3, 0, 0, X(-EBUSY, O_TXG, 3));
}

ZTEST(zsdr_req, test_serial_no_paced)
{
	/* TX is not a mode; the tx gain op is there but the limit is 0. */
	out_chk(SERNP, ZSDR_REQ_SET_MODE, ZSDR_MODE_TX, 0, 0, NOP(N_), __LINE__);
	out_chk(SERNP, ZSDR_REQ_SET_MODE, ZSDR_MODE_RX, 0, 0, X(0, O_MODE, 1), __LINE__);
	out_chk(SERNP, ZSDR_REQ_SET_MODE, ZSDR_MODE_TRIGGER, 0, 0, X(0, O_MODE, 3), __LINE__);
	out_chk(SERNP, ZSDR_REQ_SET_MODE, ZSDR_MODE_OFF | ZSDR_MODE_F_DRAIN, 0, 0, X(0, O_MODE, 0),
		__LINE__);
	out_chk(SERNP, ZSDR_REQ_SET_TX_GAIN, 0, 0, 0, X(0, O_TXG, 0), __LINE__);
	out_chk(SERNP, ZSDR_REQ_SET_TX_GAIN, 1, 0, 0, NOP(E_), __LINE__);
	/* 2 MS/s over 5: the edge to 1 MS/s is at 1414213.6. */
	out_chk(SERNP, ZSDR_REQ_SET_SAMPLE_RATE, 0, 1414214, 4, X(0, O_RATE, 2000000), __LINE__);
	out_chk(SERNP, ZSDR_REQ_SET_SAMPLE_RATE, 0, 1414213, 4, X(0, O_RATE, 1000000), __LINE__);
	out_chk(SERNP, ZSDR_REQ_SET_SAMPLE_RATE, 0, 1, 4, X(0, O_RATE, 125000), __LINE__);
	out_chk(SERNP, ZSDR_REQ_SET_SAMPLE_RATE, 0, 5000000, 4, X(0, O_RATE, 2000000), __LINE__);
}

ZTEST(zsdr_req, test_ladder_250k_over_5)
{
	/* The paced UART or USB-Serial-JTAG build: 250 kS/s over 5, the edge to 125000 at 176776.7. */
	const struct zsdr_req_caps caps = {.rate_max_hz = 250000U, .rate_count = 5U};
	const struct zsdr_req_ctx r = {&ops_ser, &caps, &rec};
	uint8_t d[4];

	sys_put_le32(176777U, d);
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_SAMPLE_RATE, 0, d, 4), 0);
	zassert_equal(rec.arg, 250000);
	sys_put_le32(176776U, d);
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_SAMPLE_RATE, 0, d, 4), 0);
	zassert_equal(rec.arg, 125000);
	sys_put_le32(1U, d);
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_SAMPLE_RATE, 0, d, 4), 0);
	zassert_equal(rec.arg, 15625);
	sys_put_le32(1000000U, d);
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_SAMPLE_RATE, 0, d, 4), 0);
	zassert_equal(rec.arg, 250000);
}

ZTEST(zsdr_req, test_ladder_2m_over_5)
{
	/* The serial ladder without the paced receiver, 2 MS/s over 5 (one edge: 1414213.6 between 2M and 1M). */
	const struct zsdr_req_caps caps = {.rate_max_hz = 2000000U, .rate_count = 5U};
	const struct zsdr_req_ctx r = {&ops_ser, &caps, &rec};
	uint8_t d[4];

	sys_put_le32(1414214U, d);
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_SAMPLE_RATE, 0, d, 4), 0);
	zassert_equal(rec.arg, 2000000);
	sys_put_le32(1414213U, d);
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_SAMPLE_RATE, 0, d, 4), 0);
	zassert_equal(rec.arg, 1000000);
	sys_put_le32(1U, d);
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_SAMPLE_RATE, 0, d, 4), 0);
	zassert_equal(rec.arg, 125000);
}

static uint16_t live_rx = 10U, live_tx = 3U;

static uint16_t f_rxmax(void *c)
{
	return live_rx;
}

static uint16_t f_txmax(void *c)
{
	return live_tx;
}

ZTEST(zsdr_req, test_live_gain_limits)
{
	/* The ops rx_gain_max / tx_gain_max replace the caps fields (70, 15), read per request. */
	struct zsdr_req_ops ops = ops_ser;
	const struct zsdr_req_ctx r = {&ops, &caps_ser, &rec};
	struct zsdr_info info;

	ops.rx_gain_max = f_rxmax;
	ops.tx_gain_max = f_txmax;
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_RX_GAIN, 10, NULL, 0), 0);
	zassert_equal(rec.op, O_RXG);
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_RX_GAIN, 11, NULL, 0), -EINVAL);
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_TX_GAIN, 3, NULL, 0), 0);
	zassert_equal(rec.op, O_TXG);
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_TX_GAIN, 4, NULL, 0), -EINVAL);
	live_rx = 20U;
	live_tx = 5U;
	zassert_equal(zsdr_req_out(&r, ZSDR_REQ_SET_RX_GAIN, 20, NULL, 0), 0);
	zassert_equal(zsdr_req_in(&r, ZSDR_REQ_GET_INFO, 0, (uint8_t *)&info, sizeof(info)),
		      (int)sizeof(info));
	zassert_equal(info.rx_gain_max, 20U);
	zassert_equal(info.tx_gain_max, 5U);
}
