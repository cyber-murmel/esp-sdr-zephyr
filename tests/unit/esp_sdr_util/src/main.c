/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <zephyr/ztest.h>

#include <esp_sdr/util/check.h>
#include <esp_sdr/util/cycles.h>
#include <esp_sdr/util/lock.h>
#include <esp_sdr/util/reg.h>
#include <esp_sdr/util/stats.h>

ZTEST_SUITE(esp_sdr_util, NULL, NULL, NULL, NULL, NULL);

ZTEST(esp_sdr_util, test_reg_update_bits_keeps_other_bits)
{
	volatile uint32_t word = 0xFFFF00FFU;

	esp_sdr_reg_update_bits(&word, 0x0000FF00U, 0x00001200U);
	zassert_equal(word, 0xFFFF12FFU);
	esp_sdr_reg_update_bits(&word, 0x000000F0U, 0xFFFFFFFFU);
	zassert_equal(word, 0xFFFF12FFU, "bits outside the mask must not change");
}

ZTEST(esp_sdr_util, test_reg_set_field_shifts_and_masks)
{
	/* Bit 12 starts clear, so a leak of field bit 4 (value 0x1F) would set it. */
	volatile uint32_t word = 0xFFFFEFFFU;

	esp_sdr_reg_set_field(&word, 0x00000F00U, 0x5U);
	zassert_equal(word, 0xFFFFE5FFU);
	esp_sdr_reg_set_field(&word, 0x00000F00U, 0x1FU);
	zassert_equal(word, 0xFFFFEFFFU, "excess bit 4 must not leak into bit 12");
	esp_sdr_reg_set_field(&word, 0x80000000U, 0U);
	zassert_equal(word, 0x7FFFEFFFU);
}

#ifndef CONFIG_ASSERT
ZTEST(esp_sdr_util, test_reg_set_field_empty_mask_is_a_no_op)
{
	volatile uint32_t word = 0x12345678U;

	esp_sdr_reg_set_field(&word, 0U, 0xFFU);
	zassert_equal(word, 0x12345678U);
}
#endif

ZTEST(esp_sdr_util, test_bits_update_is_pure)
{
	zassert_equal(esp_sdr_bits_update(0xF0F0F0F0U, 0x00FF0000U, 0x00AB0000U), 0xF0ABF0F0U);
}

ZTEST(esp_sdr_util, test_cycles_after_across_wrap)
{
	zassert_true(esp_sdr_cycles_after(10U, 5U));
	zassert_false(esp_sdr_cycles_after(5U, 10U));
	zassert_false(esp_sdr_cycles_after(5U, 5U));
	/* 20 cycles after the counter wrapped, while a plain compare says the opposite. */
	zassert_true(esp_sdr_cycles_after(10U, 0xFFFFFFF6U));
	zassert_false(esp_sdr_cycles_after(0xFFFFFFF6U, 10U));
}

ZTEST(esp_sdr_util, test_cycles_since_live_counter_moves_forward)
{
	uint32_t before = esp_sdr_cycles();

	k_busy_wait(100);
	zassert_true(esp_sdr_cycles_since(before) > 0U);
	zassert_true(esp_sdr_cycles_since(before) < 0x80000000U);
}

ZTEST(esp_sdr_util, test_cycles_after_fixed_stamps_around_wrap)
{
	/* since() is the wrapped difference: start 0xFFFFFFF0, now 0x10 is 0x20 cycles. */
	zassert_equal((uint32_t)(0x10U - 0xFFFFFFF0U), 0x20U);
	zassert_true(esp_sdr_cycles_after(0x10U, 0xFFFFFFF0U));
	zassert_false(esp_sdr_cycles_after(0xFFFFFFF0U, 0x10U));
}

ZTEST(esp_sdr_util, test_cycles_max_scope_raises_only_when_larger)
{
	uint32_t max_cycles = UINT32_MAX;
	uint32_t other_max_cycles = 0U;

	ESP_SDR_CYCLES_MAX_SCOPE(max_cycles) {
		k_busy_wait(50);
	}
	zassert_equal(max_cycles, UINT32_MAX, "a smaller time must keep the old maximum");

	ESP_SDR_CYCLES_MAX_SCOPE(other_max_cycles) {
		k_busy_wait(50);
	}
	zassert_true(other_max_cycles > 0U, "a larger time must raise the maximum");
}

ZTEST(esp_sdr_util, test_cycles_max_scope_records_on_break)
{
	uint32_t max_cycles = 0U;

	ESP_SDR_CYCLES_MAX_SCOPE(max_cycles) {
		k_busy_wait(50);
		break;
	}
	zassert_true(max_cycles > 0U);
}

static uint32_t scope_max_cycles;

static void cycles_scope_returns(void)
{
	ESP_SDR_CYCLES_MAX_SCOPE(scope_max_cycles) {
		k_busy_wait(50);
		return;
	}
}

ZTEST(esp_sdr_util, test_cycles_max_scope_records_on_return_and_goto)
{
	uint32_t max_cycles = 0U;

	scope_max_cycles = 0U;
	cycles_scope_returns();
	zassert_true(scope_max_cycles > 0U);

	ESP_SDR_CYCLES_MAX_SCOPE(max_cycles) {
		k_busy_wait(50);
		goto out;
	}
out:
	zassert_true(max_cycles > 0U);
}

ZTEST(esp_sdr_util, test_two_cycles_scopes_in_one_function_and_nested_on_one_line)
{
	uint32_t outer_cycles = 0U;
	uint32_t inner_cycles = 0U;
	uint32_t second_cycles = 0U;

	ESP_SDR_CYCLES_MAX_SCOPE(outer_cycles) { ESP_SDR_CYCLES_MAX_SCOPE(inner_cycles) { k_busy_wait(50); } }
	ESP_SDR_CYCLES_MAX_SCOPE(second_cycles) { k_busy_wait(50); }
	zassert_true(outer_cycles >= inner_cycles);
	zassert_true(inner_cycles > 0U);
	zassert_true(second_cycles > 0U);
}

struct sample_stats {
	uint32_t events;
	uint64_t bytes;
	uint16_t worst;
};

ZTEST(esp_sdr_util, test_stat_macros)
{
	struct sample_stats stats = {0};
	struct sample_stats *stats_ptr = &stats;
	int calls = 0;

	ESP_SDR_STAT_INC(stats_ptr, events);
	ESP_SDR_STAT_INC(stats_ptr, events);
	ESP_SDR_STAT_ADD(stats_ptr, bytes, 0x100000000ULL);
	ESP_SDR_STAT_ADD(stats_ptr, bytes, 5);
	zassert_equal(stats.events, 2U);
	zassert_equal(stats.bytes, 0x100000005ULL);

	ESP_SDR_STAT_MAX(stats_ptr, worst, 7);
	ESP_SDR_STAT_MAX(stats_ptr, worst, 3);
	zassert_equal(stats.worst, 7U, "a smaller non-zero value keeps the old maximum");
	ESP_SDR_STAT_MAX(stats_ptr, worst, (++calls, 9));
	zassert_equal(calls, 1, "the value is evaluated once");
	zassert_equal(stats.worst, 9U);
}

ZTEST(esp_sdr_util, test_stat_max_ignores_negative_int_for_unsigned_field)
{
	struct sample_stats stats = {.worst = 4U};
	int negative = -1;

	/* As in `if (v > max)`: int -1 against the promoted uint16 4 is not larger. */
	ESP_SDR_STAT_MAX(&stats, worst, negative);
	zassert_equal(stats.worst, 4U);
}

static K_MUTEX_DEFINE(test_lock);

static int locked_work(bool bail_out_early)
{
	ESP_SDR_MUTEX_GUARD(&test_lock);

	zassert_equal(test_lock.lock_count, 1U, "held inside the guard");
	if (bail_out_early) {
		return -EAGAIN;
	}
	return 0;
}

ZTEST(esp_sdr_util, test_mutex_guard_unlocks_on_every_exit)
{
	zassert_equal(locked_work(true), -EAGAIN);
	zassert_equal(test_lock.lock_count, 0U);
	zassert_is_null(test_lock.owner);
	zassert_equal(locked_work(false), 0);
	zassert_equal(test_lock.lock_count, 0U);
	zassert_is_null(test_lock.owner);
}

static K_MUTEX_DEFINE(second_lock);

static int guards_with_goto(void)
{
	int result = 1;

	{
		ESP_SDR_MUTEX_GUARD(&test_lock);
		ESP_SDR_MUTEX_GUARD(&second_lock); ESP_SDR_MUTEX_GUARD(&second_lock);
		zassert_equal(second_lock.lock_count, 2U, "two guards, one line, recursive");
		goto out;
	}
out:
	return result;
}

ZTEST(esp_sdr_util, test_mutex_guard_unlocks_on_goto_break_and_two_guards)
{
	zassert_equal(guards_with_goto(), 1);
	zassert_equal(test_lock.lock_count, 0U);
	zassert_equal(second_lock.lock_count, 0U);

	for (int i = 0; i < 3; i++) {
		ESP_SDR_MUTEX_GUARD(&test_lock);
		if (i == 1) {
			break;
		}
	}
	zassert_equal(test_lock.lock_count, 0U);

	{
		ESP_SDR_MUTEX_GUARD(&test_lock);
		{
			ESP_SDR_MUTEX_GUARD(&second_lock);
			zassert_equal(second_lock.lock_count, 1U);
		}
		zassert_equal(second_lock.lock_count, 0U, "inner block unlocks first");
		zassert_equal(test_lock.lock_count, 1U);
	}
	zassert_equal(test_lock.lock_count, 0U);
}

static bool irq_masked_now(void)
{
	unsigned int probe_key = arch_irq_lock();
	bool masked = !arch_irq_unlocked(probe_key);

	arch_irq_unlock(probe_key);
	return masked;
}

static bool irq_scope_returns(void)
{
	ESP_SDR_IRQ_LOCKED_SCOPE() {
		return irq_masked_now();
	}
	return false;
}

ZTEST(esp_sdr_util, test_irq_scope_masks_and_restores_on_every_exit)
{
	bool masked_in_scope = false;

	zassert_false(irq_masked_now(), "precondition: interrupts are on");

	ESP_SDR_IRQ_LOCKED_SCOPE() {
		masked_in_scope = irq_masked_now();
	}
	zassert_true(masked_in_scope, "masked inside");
	zassert_false(irq_masked_now(), "restored on normal exit");

	masked_in_scope = false;
	ESP_SDR_IRQ_LOCKED_SCOPE() {
		masked_in_scope = irq_masked_now();
		break;
	}
	zassert_true(masked_in_scope);
	zassert_false(irq_masked_now(), "restored on break");

	zassert_true(irq_scope_returns());
	zassert_false(irq_masked_now(), "restored on return");

	ESP_SDR_IRQ_LOCKED_SCOPE() {
		goto out;
	}
out:
	zassert_false(irq_masked_now(), "restored on goto");

	ESP_SDR_IRQ_LOCKED_SCOPE() { ESP_SDR_IRQ_LOCKED_SCOPE() { masked_in_scope = irq_masked_now(); } }
	zassert_false(irq_masked_now(), "nested scopes on one line restore");
}

static int failing_call_count;

static int step(int result)
{
	failing_call_count++;
	return result;
}

static int run_steps(int first, int second)
{
	ESP_SDR_RETURN_IF_ERROR(step(first));
	ESP_SDR_RETURN_IF_ERROR(step(second));
	return 42;
}

ZTEST(esp_sdr_util, test_return_if_error_returns_first_negative_once)
{
	failing_call_count = 0;
	zassert_equal(run_steps(-EIO, -ENOMEM), -EIO);
	zassert_equal(failing_call_count, 1, "expression evaluated once, second step skipped");

	failing_call_count = 0;
	zassert_equal(run_steps(0, -ENOMEM), -ENOMEM);
	zassert_equal(failing_call_count, 2);

	failing_call_count = 0;
	zassert_equal(run_steps(3, 0), 42, "a positive result is not an error");
}
