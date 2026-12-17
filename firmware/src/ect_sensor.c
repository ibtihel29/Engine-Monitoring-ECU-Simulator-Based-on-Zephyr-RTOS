/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file ect_sensor.c
 * @brief NTC coolant temperature sensor calibration table.
 */
#include "ect_sensor.h"

struct ect_point {
	int16_t dc; /* 0.1 degC */
	uint16_t mv;
};

/* Typical automotive NTC with a 2.49 kOhm pull-up to 5 V. Voltage decreases
 * monotonically with temperature.
 */
static const struct ect_point table[] = {
	{-400, 4920}, {-200, 4700}, {0, 4150},    {200, 3250},  {400, 2280},
	{600, 1480},  {800, 920},   {1000, 560},  {1200, 340},  {1400, 210},
};

#define N_POINTS (sizeof(table) / sizeof(table[0]))

static int32_t lerp(int32_t x, int32_t x0, int32_t x1, int32_t y0, int32_t y1)
{
	return y0 + (x - x0) * (y1 - y0) / (x1 - x0);
}

int16_t ect_mv_to_dc(uint16_t mv)
{
	if (mv >= table[0].mv) {
		return table[0].dc;
	}
	if (mv <= table[N_POINTS - 1].mv) {
		return table[N_POINTS - 1].dc;
	}
	for (unsigned int i = 1; i < N_POINTS; i++) {
		if (mv >= table[i].mv) {
			return (int16_t)lerp(mv, table[i - 1].mv, table[i].mv,
					     table[i - 1].dc, table[i].dc);
		}
	}
	return table[N_POINTS - 1].dc;
}

uint16_t ect_dc_to_mv(int16_t dc)
{
	if (dc <= table[0].dc) {
		return table[0].mv;
	}
	if (dc >= table[N_POINTS - 1].dc) {
		return table[N_POINTS - 1].mv;
	}
	for (unsigned int i = 1; i < N_POINTS; i++) {
		if (dc <= table[i].dc) {
			return (uint16_t)lerp(dc, table[i - 1].dc, table[i].dc,
					      table[i - 1].mv, table[i].mv);
		}
	}
	return table[N_POINTS - 1].mv;
}
