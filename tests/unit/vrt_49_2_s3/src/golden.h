/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * What the S3 build of apps/vrt_49_2 answered when this file was captured: per case the
 * replies (hex, joined by ','), the esp_sdr calls made with the state after, and the counters moved.
 * To regenerate after an intended change, run the test and keep its GOLDEN lines.
 */
{
	.group = "test_ignored",
	.name = "ign_ack",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+0,bad+0,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_cancel",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+0,bad+0,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_ack_tx",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+0,bad+0,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_padded_20",
	.replies = "640000045d5d000100080400d9c4a03b",
	.calls = "set_freq(2437);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_padded_80",
	.replies = "640000045d5d000100080400232b48b1",
	.calls = "set_freq(2437);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_padded_80_tx",
	.replies = "640000045d5d000200080400ddac5d2a",
	.calls = "tx_set_gain(0);|bits=16;tx=2437000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_cmd_odd_length",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+0,acks+0,bad+1,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_cmd_odd_length_2",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+0,acks+0,bad+1,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_empty",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+0,acks+0,bad+1,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_one_word",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+0,acks+0,bad+1,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_cmd_short",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+0,acks+0,bad+1,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_data_odd_length",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+0,acks+0,bad+1,err+0,data+0",
},
{
	.group = "test_ignored",
	.name = "ign_data_ok",
	.replies = "-",
	.calls = "tx_start(2412000000,100000);tx_write(2);|bits=16;tx=24120000"
		"00/100000",
	.stats = "cmds+0,acks+0,bad+0,err+0,data+1",
},
{
	.group = "test_ignored",
	.name = "ign_context_packet",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+0,acks+0,bad+1,err+0,data+0",
},
{
	.group = "test_rx_combined",
	.name = "rx_all_ok",
	.replies = "640000045d5d000100080400230b44bb",
	.calls = "set_freq(2437);rx_set_gain(3);rx_set_rate(1000000);|bits=12;"
		"tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_combined",
	.name = "rx_one_bad",
	.replies = "640000065d5d000100090000269de8720080000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_combined",
	.name = "rx_one_bad_permit",
	.replies = "640000065d5d0001000904005d40addd0080000010000000",
	.calls = "set_freq(2437);rx_set_rate(1000000);|bits=12;tx=2412000000/1"
		"00000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_combined",
	.name = "rx_one_bad_permit_noerr",
	.replies = "640000045d5d0001000804003d24865f",
	.calls = "set_freq(2437);rx_set_rate(1000000);|bits=12;tx=2412000000/1"
		"00000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_combined",
	.name = "rx_all_bad",
	.replies = "640000095d5d000100090000367a505508a0800010000000100000001000"
		"000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_combined",
	.name = "rx_all_bad_permit",
	.replies = "640000095d5d0001000904006b2e778708a0800010000000100000001000"
		"000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_8",
	.replies = "640000045d5d00010008040030eff950",
	.calls = "|bits=8;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_12",
	.replies = "640000045d5d000100080400a04cbb49",
	.calls = "|bits=12;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_16",
	.replies = "640000045d5d000100080400a7217f50",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_invalid",
	.replies = "640000065d5d000100090000af66614d0000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_invalid_32",
	.replies = "640000065d5d000100090000046804980000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_8_query",
	.replies = "640000045d5d0001000804004d58d752,6400000b5d5d0001000400004d5"
		"8d752082080000008fc433000000000000f4240000000a00001c70000000"
		"0",
	.calls = "|bits=8;tx=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_12_query",
	.replies = "640000045d5d000100080400e97f8133,6400000b5d5d000100040000e97"
		"f8133082080000008fc433000000000000f4240000000a00002cb0000000"
		"0",
	.calls = "|bits=12;tx=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_16_query",
	.replies = "640000045d5d0001000804001d30a520,6400000b5d5d0001000400001d3"
		"0a520082080000008fc433000000000000f4240000000a00003cf0000000"
		"0",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_processing",
	.replies = "640000065d5d000100090000952f8a7b0000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_real",
	.replies = "640000065d5d000100090000e46194880000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_unsigned",
	.replies = "640000065d5d00010009000010e34f530000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_packing_differs",
	.replies = "640000065d5d000100090000151e2e810000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_processing_noerr",
	.replies = "640000045d5d0001000800007d79a715",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_dry",
	.replies = "640000045d5d0001000800006e7530c4",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_bad_freq_no_permit",
	.replies = "640000065d5d00010009000072ea6bf10800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_good_gain_bad_permit",
	.replies = "640000065d5d0001000904007fefeefc0080000010000000",
	.calls = "|bits=8;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_format",
	.name = "rx_fmt_bad_gain_good_permit",
	.replies = "640000065d5d0001000904007f7572a60000800010000000",
	.calls = "rx_set_gain(3);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_freq",
	.name = "rx_freq_ok",
	.replies = "640000045d5d000100080400a573f190",
	.calls = "set_freq(2437);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_freq",
	.name = "rx_freq_same",
	.replies = "640000045d5d00010008040000f112d0",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_freq",
	.name = "rx_freq_fraction",
	.replies = "640000065d5d00010009000064ceb1f30800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_freq",
	.name = "rx_freq_below",
	.replies = "640000065d5d000100090000b37f830c0800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_freq",
	.name = "rx_freq_above",
	.replies = "640000065d5d00010009000003f7a76c0800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_freq",
	.name = "rx_freq_min",
	.replies = "640000045d5d000100080400b910f58b",
	.calls = "set_freq(100);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_freq",
	.name = "rx_freq_max",
	.replies = "640000045d5d000100080400851dcad2",
	.calls = "set_freq(6000);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_freq",
	.name = "rx_freq_fail",
	.replies = "640000045d5d0001000804007a86c8dd",
	.calls = "set_freq(2437);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+1,data+0",
},
{
	.group = "test_rx_freq",
	.name = "rx_freq_bad_no_errors_bit",
	.replies = "640000045d5d0001000800006de99502",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_gain",
	.name = "rx_gain_ok",
	.replies = "640000045d5d0001000804004bcc20d9",
	.calls = "rx_set_gain(5);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_gain",
	.name = "rx_gain_zero",
	.replies = "640000045d5d0001000804008710eab7",
	.calls = "rx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_gain",
	.name = "rx_gain_max",
	.replies = "640000045d5d0001000804008af38c37",
	.calls = "rx_set_gain(10);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_gain",
	.name = "rx_gain_auto",
	.replies = "640000065d5d0001000900004a743edf0080000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_gain",
	.name = "rx_gain_stage2",
	.replies = "640000065d5d0001000900004cef2ea70080000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_gain",
	.name = "rx_gain_above",
	.replies = "640000065d5d000100090000bf414b8e0080000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_gain",
	.name = "rx_gain_fraction",
	.replies = "640000065d5d0001000900001e611fd80080000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_gain",
	.name = "rx_gain_set_fails",
	.replies = "640000045d5d000100080400ac404d7c",
	.calls = "rx_set_gain(5);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+1,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_dry",
	.replies = "640000045d5d000100080000d6ea0883",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_dry_validation",
	.replies = "640000045d5d000100080000e759cc92",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_dry_validation_bad",
	.replies = "640000065d5d00010009000015abf7cc0800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_dry_validation_only",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+0,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_nack_only_ok",
	.replies = "-",
	.calls = "set_freq(2437);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+0,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_nack_only_bad",
	.replies = "640000065d5d000100090000b1bdf4d20800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_no_execution_ack",
	.replies = "-",
	.calls = "set_freq(2437);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+0,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_no_execution_ack_bad",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+0,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_query",
	.replies = "6400000b5d5d0001000400004b972f1c082080000008fc43300000000000"
		"0f4240000000a00003cf00000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_query_exec",
	.replies = "640000045d5d00010008040050dac38e,6400000c5d5d00010004000050d"
		"ac38e08a080000009141ab400000000000200000000f424000000a00001c"
		"700000000",
	.calls = "set_freq(2437);rx_set_gain(4);rx_set_rate(1000000);|bits=8;t"
		"x=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_query_exec_bad",
	.replies = "640000065d5d0001000900004193b5710800000010000000,6400000b5d5"
		"d0001000400004193b571082080000008fc433000000000000f424000000"
		"0a00003cf00000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_no_action",
	.replies = "640000045d5d00010008000001a3eb39",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_no_action_query",
	.replies = "640000045d5d0001000800008ce82500,6400000b5d5d0001000400008ce"
		"82500082080000008fc433000000000000f4240000000a00003cf0000000"
		"0",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_ids_word",
	.replies = "640000065d5d0001a0080400e0a14f0b0badc0de1badc0de",
	.calls = "set_freq(2437);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_ids_uuid",
	.replies = "6400000c5d5d0001f0080400f22f6abc1111111122222222333333334444"
		"444422222222444444446666666688888888",
	.calls = "set_freq(2437);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_ids_mixed",
	.replies = "640000095d5d0001b0080400145856630badc0de22222222444444446666"
		"666688888888",
	.calls = "set_freq(2437);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_ids_word_query",
	.replies = "6400000d5d5d0001a004000042d4c8ec0badc0de1badc0de082080000008"
		"fc433000000000000f4240000000a00003cf00000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_ids_uuid_query",
	.replies = "640000135d5d0001f00400005e1efd431111111122222222333333334444"
		"444422222222444444446666666688888888082080000008fc4330000000"
		"00000f4240000000a00003cf00000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_ids_uuid_error",
	.replies = "6400000e5d5d0001f0090000277ef4d91111111122222222333333334444"
		"4444222222224444444466666666888888880800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_modes",
	.name = "rx_ids_uuid_largest",
	.replies = "6400000c5d5d0001f0080400348e4a3e1111111122222222333333334444"
		"444422222222444444446666666688888888,640000145d5d0001f004000"
		"0348e4a3e111111112222222233333333444444442222222244444444666"
		"666668888888808a080000009141ab400000000000180000000f42400000"
		"0a00002cb00000000",
	.calls = "set_freq(2437);rx_set_gain(3);rx_set_rate(1000000);|bits=12;"
		"tx=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_fs",
	.replies = "640000045d5d000100080400f3f5649d",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_fs16",
	.replies = "640000045d5d000100080400c60e2237",
	.calls = "rx_set_rate(1000000);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_fs160",
	.replies = "640000045d5d0001000804004ca0740c",
	.calls = "rx_set_rate(100000);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_ratio8",
	.replies = "640000065d5d0001000900008794bf3a0020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_ratio200",
	.replies = "640000065d5d000100090000cba666860020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_941176_not_divisor",
	.replies = "640000065d5d000100090000a62360ed0020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_not_divisor",
	.replies = "640000065d5d000100090000e04db82c0020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_zero",
	.replies = "640000065d5d0001000900000d89e0440020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_above_fs",
	.replies = "640000065d5d000100090000af5dea370020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_fraction",
	.replies = "640000065d5d0001000900002acb782a0020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_ratio20",
	.replies = "640000045d5d000100080400c8bf7aa6",
	.calls = "rx_set_rate(800000);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_ratio100",
	.replies = "640000045d5d000100080400c9e0d8df",
	.calls = "rx_set_rate(160000);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_ratio17",
	.replies = "640000065d5d0001000900007df6bcc60020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_rx_rate",
	.name = "rx_rate_set_fails",
	.replies = "640000045d5d000100080400ffc7742b",
	.calls = "rx_set_rate(1000000);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+1,data+0",
},
{
	.group = "test_rx_stream",
	.name = "burst_16_first",
	.replies = "64/fab536aa/42e000105d5d0001000004d20000008438f48cd0a8208002"
		"0000000800000f42400000000008fc433000000000000f4240000000a000"
		"03cf0000000000000004,184/19777e07/14e0002e5d5d0001000004d200"
		"00008438f48cd0fe0cfe0cfe31fe67fe56fec2fe7bff1dfea0ff78fec5ff"
		"d3feea002eff0f0089ff3400e4ff59013fff7e019affa3fe0dffc8fe68ff"
		"edfec30012ff1e0037ff79005cffd40081002f00a6008a00cb00e500f001"
		"400115019b013afe0e015ffe690184fec401a9ff1f01ceff7a01f3ffd5fe"
		"300030fe55008bfe7a00e6fe9f0141fec4019cfee9fe0fff0efe6aff33fe"
		"c5ff58ff20ff7dff7bffa2ffd601ff003153053000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_16_again",
	.replies = "184/f23fac50/14e1002e5d5d0001000004d20000008438f48cd0fe0cfe0"
		"cfe31fe67fe56fec2fe7bff1dfea0ff78fec5ffd3feea002eff0f0089ff3"
		"400e4ff59013fff7e019affa3fe0dffc8fe68ffedfec30012ff1e0037ff7"
		"9005cffd40081002f00a6008a00cb00e500f001400115019b013afe0e015"
		"ffe690184fec401a9ff1f01ceff7a01f3ffd5fe300030fe55008bfe7a00e"
		"6fe9f0141fec4019cfee9fe0fff0efe6aff33fec5ff58ff20ff7dff7bffa"
		"2ffd601ff003153053000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_8_first",
	.replies = "64/152b2e53/42e100105d5d0001000004d20000008438f48cd0a8208002"
		"0000000800000f42400000000008fc433000000000000f4240000000a000"
		"01c70000000000000004,104/08673520/14e2001a5d5d0001000004d200"
		"00008438f48cd083838c9a96b19fc7a8deb1f5bb0cc422cd39d650e067e9"
		"83f29afbb105c80ede17f5200c2a2333393c5045674f84589a61b16ac874"
		"df7df58c0c95239f3aa850b167ba84c49bcdb1d6c8dfdfe9f67f0c530530"
		"00",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_8_again",
	.replies = "104/00bce0eb/14e3001a5d5d0001000004d20000008438f48cd083838c9"
		"a96b19fc7a8deb1f5bb0cc422cd39d650e067e983f29afbb105c80ede17f"
		"5200c2a2333393c5045674f84589a61b16ac874df7df58c0c95239f3aa85"
		"0b167ba84c49bcdb1d6c8dfdfe9f67f0c53053000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_12_first",
	.replies = "64/e9fdd920/42e200105d5d0001000004d20000008438f48cd0a8208002"
		"0000000800000f42400000000008fc433000000000000f4240000000a000"
		"02cb0000000000000004,144/1dda568e/14e400245d5d0001000004d200"
		"00008438f48cd08308308c499c958b089ecc74a80de0b14f4cba80b8c3c2"
		"24cd0390d644fcdf8668e8c834f209a0fb4b0c048c780dcde4170f502040"
		"bc29822832c3943c050045466c4e883857c9a4610b106a4c7c738de87ccf"
		"548c00c095422c9e8398a7c504b10670ba483cc389a8cccb14d60c80df4d"
		"ece88f587fc0c453053000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_12_again",
	.replies = "144/73e6c7be/14e500245d5d0001000004d20000008438f48cd08308308"
		"c499c958b089ecc74a80de0b14f4cba80b8c3c224cd0390d644fcdf8668e"
		"8c834f209a0fb4b0c048c780dcde4170f502040bc29822832c3943c05004"
		"5466c4e883857c9a4610b106a4c7c738de87ccf548c00c095422c9e8398a"
		"7c504b10670ba483cc389a8cccb14d60c80df4dece88f587fc0c45305300"
		"0",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_16_after_bits",
	.replies = "64/0b6089ce/42e300105d5d0001000004d20000008438f48cd0a8208002"
		"0000000800000f42400000000008fc433000000000000f4240000000a000"
		"03cf0000000000000004,184/0e94f301/14e6002e5d5d0001000004d200"
		"00008438f48cd0fe0cfe0cfe31fe67fe56fec2fe7bff1dfea0ff78fec5ff"
		"d3feea002eff0f0089ff3400e4ff59013fff7e019affa3fe0dffc8fe68ff"
		"edfec30012ff1e0037ff79005cffd40081002f00a6008a00cb00e500f001"
		"400115019b013afe0e015ffe690184fec401a9ff1f01ceff7a01f3ffd5fe"
		"300030fe55008bfe7a00e6fe9f0141fec4019cfee9fe0fff0efe6aff33fe"
		"c5ff58ff20ff7dff7bffa2ffd601ff003153043000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_rate_change",
	.replies = "64/1d130fd3/42e400105d5d0001000004d20000008438f48cd0a8208002"
		"00000008000000f4240000000008fc4330000000000000f424000000a000"
		"03cf0000000000000004,184/5c06a2f4/14e7002e5d5d0001000004d200"
		"00008438f48cd0fe0cfe0cfe31fe67fe56fec2fe7bff1dfea0ff78fec5ff"
		"d3feea002eff0f0089ff3400e4ff59013fff7e019affa3fe0dffc8fe68ff"
		"edfec30012ff1e0037ff79005cffd40081002f00a6008a00cb00e500f001"
		"400115019b013afe0e015ffe690184fec401a9ff1f01ceff7a01f3ffd5fe"
		"300030fe55008bfe7a00e6fe9f0141fec4019cfee9fe0fff0efe6aff33fe"
		"c5ff58ff20ff7dff7bffa2ffd67fff003153043000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_rate_same",
	.replies = "184/96ed1c2e/14e8002e5d5d0001000004d20000008438f48cd0fe0cfe0"
		"cfe31fe67fe56fec2fe7bff1dfea0ff78fec5ffd3feea002eff0f0089ff3"
		"400e4ff59013fff7e019affa3fe0dffc8fe68ffedfec30012ff1e0037ff7"
		"9005cffd40081002f00a6008a00cb00e500f001400115019b013afe0e015"
		"ffe690184fec401a9ff1f01ceff7a01f3ffd5fe300030fe55008bfe7a00e"
		"6fe9f0141fec4019cfee9fe0fff0efe6aff33fec5ff58ff20ff7dff7bffa"
		"2ffd67fff003153043000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_period_999",
	.replies = "184/7da5ce79/14e9002e5d5d0001000004d20000008438f48cd0fe0cfe0"
		"cfe31fe67fe56fec2fe7bff1dfea0ff78fec5ffd3feea002eff0f0089ff3"
		"400e4ff59013fff7e019affa3fe0dffc8fe68ffedfec30012ff1e0037ff7"
		"9005cffd40081002f00a6008a00cb00e500f001400115019b013afe0e015"
		"ffe690184fec401a9ff1f01ceff7a01f3ffd5fe300030fe55008bfe7a00e"
		"6fe9f0141fec4019cfee9fe0fff0efe6aff33fec5ff58ff20ff7dff7bffa"
		"2ffd67fff003153043000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_period_1000",
	.replies = "64/83911d52/42e500105d5d0001000004d20000008438f48cd028208002"
		"00000008000000f4240000000008fc4330000000000000f424000000a000"
		"03cf0000000000000004,184/9b0dbec1/14ea002e5d5d0001000004d200"
		"00008438f48cd0fe0cfe0cfe31fe67fe56fec2fe7bff1dfea0ff78fec5ff"
		"d3feea002eff0f0089ff3400e4ff59013fff7e019affa3fe0dffc8fe68ff"
		"edfec30012ff1e0037ff79005cffd40081002f00a6008a00cb00e500f001"
		"400115019b013afe0e015ffe690184fec401a9ff1f01ceff7a01f3ffd5fe"
		"300030fe55008bfe7a00e6fe9f0141fec4019cfee9fe0fff0efe6aff33fe"
		"c5ff58ff20ff7dff7bffa2ffd67fff003153043000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_period_again",
	.replies = "184/70456c96/14eb002e5d5d0001000004d20000008438f48cd0fe0cfe0"
		"cfe31fe67fe56fec2fe7bff1dfea0ff78fec5ffd3feea002eff0f0089ff3"
		"400e4ff59013fff7e019affa3fe0dffc8fe68ffedfec30012ff1e0037ff7"
		"9005cffd40081002f00a6008a00cb00e500f001400115019b013afe0e015"
		"ffe690184fec401a9ff1f01ceff7a01f3ffd5fe300030fe55008bfe7a00e"
		"6fe9f0141fec4019cfee9fe0fff0efe6aff33fec5ff58ff20ff7dff7bffa"
		"2ffd67fff003153043000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_freq_change",
	.replies = "64/d01f2718/42e600105d5d0001000004d20000008438f48cd0a8208002"
		"00000008000000f4240000000009141ab4000000000000f424000000a000"
		"03cf0000000000000004,184/8d2c59f0/14ec002e5d5d0001000004d200"
		"00008438f48cd0fe0cfe0cfe31fe67fe56fec2fe7bff1dfea0ff78fec5ff"
		"d3feea002eff0f0089ff3400e4ff59013fff7e019affa3fe0dffc8fe68ff"
		"edfec30012ff1e0037ff79005cffd40081002f00a6008a00cb00e500f001"
		"400115019b013afe0e015ffe690184fec401a9ff1f01ceff7a01f3ffd5fe"
		"300030fe55008bfe7a00e6fe9f0141fec4019cfee9fe0fff0efe6aff33fe"
		"c5ff58ff20ff7dff7bffa2ffd67fff003153043000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_full_16",
	.replies = "64/92dc24ff/42e700105d5d0001000004d20000008438f48cd0a8208002"
		"0000000800000f42400000000008fc433000000000000f4240000000a000"
		"03cf0000000000000004,1432/9d65065e/14ed01665d5d0001000004d20"
		"000008438f48cd0fe0cfe0cfe31fe67fe56fec2.019d010301c2015e01e7"
		"01b953041000,1432/78941c3e/14ee01665d5d0001000004d2000000843"
		"a443e50fe24fe2cfe49fe87fe6efee2.01b5012301da017efe1701d95304"
		"0000,1432/d1eda5c7/14ef01665d5d0001000004d2000000843b93efd0f"
		"e3cfe4cfe61fea7fe86ff02.01cd014301f2019efe2ffe1153040000,141"
		"6/5fc8df91/14e001625d5d0001000004d2000000843ce3a150fe54fe6cf"
		"e79fec7fe9eff22.0151fff70176005201ff00ad53042000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_full_8",
	.replies = "64/ad9018ac/42e800105d5d0001000004d20000008438f48cd0a8208002"
		"0000000800000f42400000000008fc433000000000000f4240000000a000"
		"01c70000000000000004,1432/520628b3/14e101665d5d0001000004d20"
		"000008438f48cd083838c9a96b19fc7a8deb1f5.52055b1b64326d497760"
		"867653041000,1424/c099d061/14e201645d5d0001000004d2000000843"
		"b93efd08f9398aaa2c1abd7b4eebd05.39ba42d04be754fe5e157f2b5304"
		"2000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_full_12",
	.replies = "64/f0203a67/42e900105d5d0001000004d20000008438f48cd0a8208002"
		"0000000800000f42400000000008fc433000000000000f4240000000a000"
		"02cb0000000000000004,1428/975f5447/14e301655d5d0001000004d20"
		"000008438f48cd08308308c499c958b089ecc74.ad0bb0b64d1cbf8e88c8"
		"cff453041000,1428/7abecf1f/14e401655d5d0001000004d2000000843"
		"ab2dea0d20160db42cce48438edc5a4.fc04e005464c0e87b817c9845304"
		"0000,1428/fc7f768f/14e501655d5d0001000004d2000000843c7130702"
		"10af02a4c5c338dc83ccf34.4b0e70544fdc5d81487fc2b453042000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_full_12_odd",
	.replies = "1428/978ea767/14e601655d5d0001000004d20000008438f48cd0830830"
		"8c499c958b089ecc74.ad0bb0b64d1cbf8e88c8cff453041000,1428/cc2"
		"163c0/14e701655d5d0001000004d2000000843ab2dea0d20160db42cce4"
		"8438edc5a4.fc04e005464c0e87b817c98453040000,1416/e89acbc8/14"
		"e801625d5d0001000004d2000000843c713070210af02a4c5c338dc83ccf"
		"34.2608c02f4a2c388b9841cd0453040000",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_stream",
	.name = "burst_12_tiny",
	.replies = "-",
	.calls = "-",
	.stats = "-",
},
{
	.group = "test_rx_twice",
	.name = "rx_twice",
	.replies = "640000045d5d00010008040067bceedc,640000045d5d00010008040067b"
		"ceedc",
	.calls = "set_freq(2437);|bits=16;tx=2412000000/100000",
	.stats = "cmds+2,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_query_initial",
	.replies = "6400000c5d5d000200040000a45fb78408a080000008fc43300000000000"
		"0000000000186a000000a00003cf00000000",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_freq_ok",
	.replies = "640000045d5d000200080400a86d81d7",
	.calls = "tx_set_gain(0);|bits=16;tx=2437000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_freq_fraction",
	.replies = "640000065d5d000200090000375fd8170800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_freq_below",
	.replies = "640000065d5d000200090000139a5cd10800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_freq_above",
	.replies = "640000065d5d000200090000a31278b10800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_rate_ok",
	.replies = "640000045d5d0002000804003c4537c5",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/5000000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_rate_max",
	.replies = "640000045d5d0002000804009e85596f",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/20000000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_rate_above",
	.replies = "640000065d5d0002000900003b9aaeff0020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_rate_not_divisor",
	.replies = "640000065d5d0002000900007d91b33f0020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_rate_zero",
	.replies = "640000065d5d000200090000e2b445a40020000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_gain_ok",
	.replies = "640000045d5d00020008040046d2509e",
	.calls = "tx_set_gain(4);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_gain_max",
	.replies = "640000045d5d00020008040062464674",
	.calls = "tx_set_gain(8);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_gain_above",
	.replies = "640000065d5d0002000900001fa494530080000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_gain_negative",
	.replies = "640000065d5d0002000900009c270f240080000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_gain_stage2",
	.replies = "640000065d5d000200090000b42d65110080000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_8",
	.replies = "640000045d5d000200080400f680f0d7",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_12",
	.replies = "640000045d5d000200080400d356c2c3",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_16",
	.replies = "640000045d5d000200080400d43b06da",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_invalid",
	.replies = "640000065d5d00020009000057a42afb0000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_all",
	.replies = "640000045d5d000200080400bfe4f241,6400000c5d5d000200040000bfe"
		"4f24108a0800000092bf238000000000001000000098968000000a00002c"
		"b00000000",
	.calls = "tx_set_gain(2);|bits=16;tx=2462000000/10000000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_one_bad_permit",
	.replies = "640000065d5d000200090400fa741ad50080000010000000",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_dry",
	.replies = "640000045d5d00020008000000b3eb9e",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_nack_only_ok",
	.replies = "-",
	.calls = "tx_set_gain(0);|bits=16;tx=2437000000/100000",
	.stats = "cmds+1,acks+0,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_nack_only_bad",
	.replies = "640000065d5d000200090000e22c9d360800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_active_changed",
	.replies = "640000045d5d0002000804005933ebdb",
	.calls = "tx_set_gain(0);tx_stop();|bits=16;tx=2472000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_active_same",
	.replies = "640000045d5d000200080400f5d7fd75",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_query_final",
	.replies = "6400000c5d5d000200040000f5f23ae508a080000008fc43300000000000"
		"0000000000186a000000a00003cf00000000",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_other_id",
	.replies = "64000004123456780008040091a69c46",
	.calls = "tx_set_gain(0);|bits=16;tx=2437000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_8_query",
	.replies = "640000045d5d000200080400b59a9ce4,6400000c5d5d000200040000b59"
		"a9ce408a080000008fc433000000000000000000000186a000000a00001c"
		"700000000",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_12_query",
	.replies = "640000045d5d000200080400cb8555c1,6400000c5d5d000200040000cb8"
		"555c108a080000008fc433000000000000000000000186a000000a00002c"
		"b00000000",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_16_query",
	.replies = "640000045d5d0002000804003fca71d2,6400000c5d5d0002000400003fc"
		"a71d208a080000008fc433000000000000000000000186a000000a00003c"
		"f00000000",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_dry",
	.replies = "640000045d5d000200080000636b4083",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_processing",
	.replies = "640000065d5d000200090000321b3d730000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_real",
	.replies = "640000065d5d0002000900000cd45ecb0000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_unsigned",
	.replies = "640000065d5d00020009000032199ba10000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_packing_differs",
	.replies = "640000065d5d00020009000067ef74010000800010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_bad_freq_no_permit",
	.replies = "640000065d5d000200090000193107570800000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_fmt_good_gain_bad_permit",
	.replies = "640000065d5d000200090400c3b6b33b0080000010000000",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_no_action",
	.replies = "640000045d5d000200080000ee9e4ed9",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_no_action_query",
	.replies = "640000045d5d00020008000082949985,6400000c5d5d000200040000829"
		"4998508a080000008fc433000000000000000000000186a000000a00003c"
		"f00000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_rate_fraction",
	.replies = "640000045d5d000200080400795a11ce",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/2",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_freq_min",
	.replies = "640000045d5d00020008040051a53fc8",
	.calls = "tx_set_gain(0);|bits=16;tx=100000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_freq_max",
	.replies = "640000045d5d0002000804006da80091",
	.calls = "tx_set_gain(0);|bits=16;tx=6000000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_gain_fraction",
	.replies = "640000065d5d0002000900004df0763c0080000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_no_execution_ack",
	.replies = "-",
	.calls = "tx_set_gain(0);|bits=16;tx=2437000000/100000",
	.stats = "cmds+1,acks+0,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_no_execution_ack_bad",
	.replies = "-",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+0,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_permit_noerr_bit",
	.replies = "640000045d5d000200080400fc6a4e40",
	.calls = "tx_set_gain(0);|bits=16;tx=2437000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_all_bad",
	.replies = "640000095d5d0002000900003b64201208a0800010000000100000001000"
		"000010000000",
	.calls = "|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_all_bad_permit",
	.replies = "640000095d5d000200090400cc1ac08f08a0800010000000100000001000"
		"000010000000",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_gain_set_fails",
	.replies = "640000045d5d0002000804000b74fa74",
	.calls = "tx_set_gain(4);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+1,data+0",
},
{
	.group = "test_tx",
	.name = "tx_ids_word",
	.replies = "640000065d5d0002a0080400081485480badc0de1badc0de",
	.calls = "tx_set_gain(0);|bits=16;tx=2437000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_ids_uuid",
	.replies = "6400000c5d5d0002f00804001a9aa0ff1111111122222222333333334444"
		"444422222222444444446666666688888888",
	.calls = "tx_set_gain(0);|bits=16;tx=2437000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_ids_mixed",
	.replies = "640000095d5d0002b0080400fb65f3830badc0de22222222444444446666"
		"666688888888",
	.calls = "tx_set_gain(0);|bits=16;tx=2437000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_ids_word_query",
	.replies = "6400000e5d5d0002a0040000e5e07fe40badc0de1badc0de08a080000008"
		"fc433000000000000000000000186a000000a00003cf00000000",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_ids_uuid_query",
	.replies = "640000145d5d0002f0040000f92a4a4b1111111122222222333333334444"
		"44442222222244444444666666668888888808a080000008fc4330000000"
		"00000000000000186a000000a00003cf00000000",
	.calls = "tx_set_gain(0);|bits=16;tx=2412000000/100000",
	.stats = "cmds+1,acks+1,bad+0,err+0,data+0",
},
{
	.group = "test_tx",
	.name = "tx_ids_uuid_largest",
	.replies = "6400000c5d5d0002f0080400a952412d1111111122222222333333334444"
		"444422222222444444446666666688888888,640000145d5d0002f004000"
		"0a952412d111111112222222233333333444444442222222244444444666"
		"666668888888808a080000009141ab400000000000180000004c4b400000"
		"0a00002cb00000000",
	.calls = "tx_set_gain(3);|bits=16;tx=2437000000/5000000",
	.stats = "cmds+1,acks+2,bad+0,err+0,data+0",
},
