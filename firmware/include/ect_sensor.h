/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file ect_sensor.h
 * @brief Engine Coolant Temperature (NTC thermistor) signal conversion.
 *
 * The sensor is an NTC in a 5 V voltage divider: the voltage decreases when
 * the temperature increases. Conversion uses a calibration table with linear
 * interpolation, as is common in ECU software.
 */
#ifndef ECU_ECT_SENSOR_H_
#define ECU_ECT_SENSOR_H_

#include <stdbool.h>
#include <stdint.h>

/** Below this voltage the circuit is considered shorted to ground. */
#define ECT_MV_MIN 100
/** Above this voltage the circuit is considered open (P0118). */
#define ECT_MV_MAX 4950
/** Fail-safe substitute temperature used when the signal is invalid. */
#define ECT_SUBSTITUTE_DC 900

/** Convert a sensor voltage (mV) to a temperature (0.1 degC). */
int16_t ect_mv_to_dc(uint16_t mv);

/** Convert a temperature (0.1 degC) to the sensor voltage (mV). Used by the plant model. */
uint16_t ect_dc_to_mv(int16_t dc);

/** @return true if @p mv is inside the electrically valid range. */
static inline bool ect_mv_valid(uint16_t mv)
{
	return mv >= ECT_MV_MIN && mv <= ECT_MV_MAX;
}

#endif /* ECU_ECT_SENSOR_H_ */
