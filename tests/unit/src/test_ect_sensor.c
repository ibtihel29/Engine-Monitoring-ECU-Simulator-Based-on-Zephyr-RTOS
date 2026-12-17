/* SPDX-License-Identifier: Apache-2.0 */
/**
 * Unit tests of the coolant temperature sensor conversion.
 */
#include <stdlib.h>

#include <zephyr/ztest.h>

#include "ect_sensor.h"

ZTEST_SUITE(ect_sensor, NULL, NULL, NULL, NULL, NULL);

ZTEST(ect_sensor, test_calibration_points)
{
	zassert_equal(ect_mv_to_dc(4150), 0);
	zassert_equal(ect_mv_to_dc(920), 800);
	zassert_equal(ect_dc_to_mv(1000), 560);
}

ZTEST(ect_sensor, test_interpolation_between_points)
{
	/* Halfway between 80 degC (920 mV) and 100 degC (560 mV). */
	zassert_equal(ect_mv_to_dc(740), 900);
}

ZTEST(ect_sensor, test_voltage_decreases_with_temperature)
{
	for (int dc = -400; dc < 1400; dc += 10) {
		zassert_true(ect_dc_to_mv(dc) >= ect_dc_to_mv(dc + 10), "not monotonic at %d", dc);
	}
}

ZTEST(ect_sensor, test_round_trip_within_half_degree)
{
	for (int dc = -400; dc <= 1400; dc += 25) {
		int back = ect_mv_to_dc(ect_dc_to_mv(dc));

		zassert_true(abs(back - dc) <= 5, "%d -> %d", dc, back);
	}
}

ZTEST(ect_sensor, test_out_of_table_values_are_clamped)
{
	zassert_equal(ect_mv_to_dc(5000), -400);
	zassert_equal(ect_mv_to_dc(0), 1400);
	zassert_equal(ect_dc_to_mv(-1000), 4920);
}

ZTEST(ect_sensor, test_electrical_range_check)
{
	zassert_false(ect_mv_valid(4985), "open circuit must be invalid");
	zassert_false(ect_mv_valid(20), "short to ground must be invalid");
	zassert_true(ect_mv_valid(ect_dc_to_mv(900)));
	zassert_true(ect_mv_valid(ect_dc_to_mv(-400)), "-40 degC must still be valid");
}
