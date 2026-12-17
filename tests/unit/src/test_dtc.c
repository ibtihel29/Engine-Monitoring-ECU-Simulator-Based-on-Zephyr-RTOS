/* SPDX-License-Identifier: Apache-2.0 */
/**
 * Unit tests of the DTC manager: debouncing, UDS status bits, maturation,
 * healing, aging, freeze frame and mode derivation.
 */
#include <zephyr/ztest.h>

#include "dtc.h"

static const struct dtc_freeze_frame ff_a = {.timestamp_ms = 1, .rpm = 1111};
static const struct dtc_freeze_frame ff_b = {.timestamp_ms = 2, .rpm = 2222};

/** Report @p n identical results 100 ms apart, starting at *t. */
static uint32_t report_n(enum dtc_id id, bool failed, int n, uint32_t *t)
{
	uint32_t ev = 0;

	for (int i = 0; i < n; i++) {
		ev |= dtc_report(id, failed, *t, &ff_a);
		*t += 100;
	}
	return ev;
}

static uint8_t status_of(enum dtc_id id)
{
	struct dtc_record r;

	zassert_true(dtc_get(id, &r));
	return r.status;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	dtc_init();
}

ZTEST_SUITE(dtc, NULL, NULL, before, NULL, NULL);

ZTEST(dtc, test_initial_status_is_not_completed)
{
	zassert_equal(status_of(DTC_P0217), DTC_ST_TNCSLC | DTC_ST_TNCTOC);
	zassert_false(dtc_mil_requested());
	zassert_equal(dtc_required_mode(), ECU_MODE_NORMAL);
}

ZTEST(dtc, test_debounce_requires_consecutive_failures)
{
	const struct dtc_def *d = dtc_def_get(DTC_P0217);
	uint32_t t = 0;

	zassert_equal(report_n(DTC_P0217, true, d->fail_samples - 1, &t), 0);
	zassert_false(status_of(DTC_P0217) & DTC_ST_TF, "failed too early");

	uint32_t ev = report_n(DTC_P0217, true, 1, &t);

	zassert_true(ev & DTC_EVT_FAILED);
	zassert_equal(status_of(DTC_P0217),
		      DTC_ST_TF | DTC_ST_TFTOC | DTC_ST_PDTC | DTC_ST_TFSLC);
}

ZTEST(dtc, test_pass_resets_fault_counter)
{
	const struct dtc_def *d = dtc_def_get(DTC_P0217);
	uint32_t t = 0;

	/* Intermittent signal: never fail_samples failures in a row. */
	for (int i = 0; i < 10; i++) {
		report_n(DTC_P0217, true, d->fail_samples - 1, &t);
		report_n(DTC_P0217, false, 1, &t);
	}
	zassert_false(status_of(DTC_P0217) & DTC_ST_TF);
}

ZTEST(dtc, test_confirmation_after_persistent_failure)
{
	const struct dtc_def *d = dtc_def_get(DTC_P0217);
	uint32_t t = 0;
	uint32_t ev = report_n(DTC_P0217, true, d->fail_samples, &t);

	zassert_false(ev & DTC_EVT_CONFIRMED, "confirmed before maturation time");
	zassert_false(dtc_mil_requested());

	ev = report_n(DTC_P0217, true, d->confirm_ms / 100, &t);
	zassert_true(ev & DTC_EVT_CONFIRMED);
	zassert_true(status_of(DTC_P0217) & DTC_ST_CDTC);
	zassert_true(status_of(DTC_P0217) & DTC_ST_WIR);
	zassert_true(dtc_mil_requested());
}

ZTEST(dtc, test_zero_confirm_time_confirms_immediately)
{
	uint32_t t = 0;
	uint32_t ev = report_n(DTC_P0606, true, 1, &t);

	zassert_equal(ev, DTC_EVT_FAILED | DTC_EVT_CONFIRMED);
}

ZTEST(dtc, test_heal_keeps_confirmed_and_clears_mil)
{
	const struct dtc_def *d = dtc_def_get(DTC_P0524);
	uint32_t t = 0;

	report_n(DTC_P0524, true, d->fail_samples + d->confirm_ms / 100, &t);
	zassert_true(status_of(DTC_P0524) & DTC_ST_CDTC);

	zassert_equal(report_n(DTC_P0524, false, d->pass_samples - 1, &t), 0);
	zassert_true(status_of(DTC_P0524) & DTC_ST_TF, "healed too early");

	zassert_true(report_n(DTC_P0524, false, 1, &t) & DTC_EVT_PASSED);

	uint8_t st = status_of(DTC_P0524);

	zassert_false(st & (DTC_ST_TF | DTC_ST_PDTC | DTC_ST_WIR));
	zassert_true(st & (DTC_ST_CDTC | DTC_ST_TFTOC | DTC_ST_TFSLC));
	zassert_false(dtc_mil_requested());
}

ZTEST(dtc, test_aging_clears_confirmed)
{
	const struct dtc_def *d = dtc_def_get(DTC_P0219);
	uint32_t t = 0;

	report_n(DTC_P0219, true, d->fail_samples + d->confirm_ms / 100, &t);
	report_n(DTC_P0219, false, d->pass_samples, &t);
	zassert_true(status_of(DTC_P0219) & DTC_ST_CDTC);

	t += CONFIG_ECU_DTC_AGING_MS;
	zassert_true(dtc_report(DTC_P0219, false, t, NULL) & DTC_EVT_AGED);
	zassert_false(status_of(DTC_P0219) & DTC_ST_CDTC);
	zassert_true(status_of(DTC_P0219) & DTC_ST_TFSLC, "history bit must survive aging");
}

ZTEST(dtc, test_freeze_frame_captured_on_first_failure_only)
{
	const struct dtc_def *d = dtc_def_get(DTC_P0606);
	struct dtc_record r;
	uint32_t t = 0;

	dtc_report(DTC_P0606, true, t, &ff_a);
	report_n(DTC_P0606, false, d->pass_samples, &t);
	dtc_report(DTC_P0606, true, t, &ff_b);

	zassert_true(dtc_get(DTC_P0606, &r));
	zassert_equal(r.occurrences, 2);
	zassert_true(r.freeze_valid);
	zassert_equal(r.freeze.rpm, ff_a.rpm, "freeze frame overwritten");
}

ZTEST(dtc, test_clear_resets_fault_memory)
{
	uint32_t t = 0;

	report_n(DTC_P0606, true, 1, &t);
	dtc_clear_all();

	struct dtc_record r;

	zassert_true(dtc_get(DTC_P0606, &r));
	zassert_equal(r.status, DTC_ST_TNCSLC | DTC_ST_TNCTOC);
	zassert_equal(r.occurrences, 0);
	zassert_false(r.freeze_valid);
}

ZTEST(dtc, test_mode_follows_severity)
{
	uint32_t t = 0;

	report_n(DTC_P0562, true, dtc_def_get(DTC_P0562)->fail_samples, &t);
	zassert_equal(dtc_required_mode(), ECU_MODE_DEGRADED);

	report_n(DTC_P0524, true, dtc_def_get(DTC_P0524)->fail_samples, &t);
	zassert_equal(dtc_required_mode(), ECU_MODE_LIMP_HOME);
}

ZTEST(dtc, test_invalid_id_is_rejected)
{
	struct dtc_record r;

	zassert_equal(dtc_report(DTC_COUNT, true, 0, NULL), 0);
	zassert_false(dtc_get(DTC_COUNT, &r));
	zassert_is_null(dtc_def_get(DTC_COUNT));
}

ZTEST(dtc, test_find_is_case_insensitive)
{
	zassert_equal(dtc_find("P0217"), DTC_P0217);
	zassert_equal(dtc_find("p0606"), DTC_P0606);
	zassert_equal(dtc_find("P02"), -1);
	zassert_equal(dtc_find("P02170"), -1);
	zassert_equal(dtc_find(""), -1);
}
