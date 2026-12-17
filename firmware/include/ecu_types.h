/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file ecu_types.h
 * @brief Data types shared by every ECU module.
 *
 * All physical values use fixed-point integers, as production ECU software
 * does, so the diagnostic layer never depends on an FPU.
 */
#ifndef ECU_TYPES_H_
#define ECU_TYPES_H_

#include <stdbool.h>
#include <stdint.h>

/** One acquisition snapshot, produced by the sampler task. */
struct ecu_sample {
	uint32_t timestamp_ms; /**< Kernel uptime at acquisition. */
	uint32_t seq;          /**< Monotonic sample counter. */
	int16_t ect_dc;        /**< Engine coolant temperature, 0.1 degC (set by diagnostics). */
	uint16_t ect_mv;       /**< ECT sensor raw voltage, mV (0..5000). */
	uint16_t rpm;          /**< Engine speed, rev/min. */
	uint16_t speed_kmh;    /**< Vehicle speed, km/h. */
	uint16_t oil_kpa;      /**< Oil pressure, kPa (100 kPa = 1 bar). */
	uint16_t batt_mv;      /**< System voltage, mV. */
	uint8_t throttle_pct;  /**< Throttle position, %. */
	uint8_t gear;          /**< Engaged gear, 0 = neutral. */
};

/** ECU operating mode, derived from the active DTCs. */
enum ecu_mode {
	ECU_MODE_NORMAL = 0, /**< No active fault. */
	ECU_MODE_DEGRADED,   /**< Warning-level fault active, full function kept. */
	ECU_MODE_LIMP_HOME,  /**< Critical fault active: torque and rpm limited. */
	ECU_MODE_COUNT
};

static inline const char *ecu_mode_name(enum ecu_mode mode)
{
	static const char *const names[ECU_MODE_COUNT] = {
		"NORMAL", "DEGRADED", "LIMP_HOME",
	};

	return (mode < ECU_MODE_COUNT) ? names[mode] : "?";
}

#endif /* ECU_TYPES_H_ */
