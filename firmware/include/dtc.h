/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file dtc.h
 * @brief Diagnostic Trouble Code (DTC) manager.
 *
 * Implements a reduced version of the ISO 14229-1 (UDS) fault memory:
 *  - one status byte per DTC with the standard UDS bit layout,
 *  - counter-based debouncing through a Fault Detection Counter (FDC,
 *    -128 = passed, +127 = failed),
 *  - pending -> confirmed maturation, aging of healed confirmed DTCs,
 *  - occurrence counter and a freeze frame captured at the first failure.
 *
 * The module is free of hardware dependencies and is unit tested with ztest.
 * All functions are thread safe.
 */
#ifndef ECU_DTC_H_
#define ECU_DTC_H_

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/sys/util.h>

#include "ecu_types.h"

/** Supported DTCs (SAE J2012 / ISO 15031-6 codes). */
enum dtc_id {
	DTC_P0118 = 0, /**< ECT sensor circuit high (open circuit). */
	DTC_P0217,     /**< Engine coolant over-temperature. */
	DTC_P0219,     /**< Engine overspeed. */
	DTC_P0524,     /**< Engine oil pressure too low. */
	DTC_P0562,     /**< System voltage low. */
	DTC_P0563,     /**< System voltage high. */
	DTC_P0606,     /**< Control module processor fault (task watchdog). */
	DTC_COUNT
};

enum dtc_severity {
	DTC_SEV_WARNING = 0, /**< Puts the ECU in DEGRADED mode. */
	DTC_SEV_CRITICAL,    /**< Puts the ECU in LIMP_HOME mode. */
};

/** @name UDS DTC status bits (ISO 14229-1, D.2)
 * @{
 */
#define DTC_ST_TF     BIT(0) /**< testFailed */
#define DTC_ST_TFTOC  BIT(1) /**< testFailedThisOperationCycle */
#define DTC_ST_PDTC   BIT(2) /**< pendingDTC */
#define DTC_ST_CDTC   BIT(3) /**< confirmedDTC */
#define DTC_ST_TNCSLC BIT(4) /**< testNotCompletedSinceLastClear */
#define DTC_ST_TFSLC  BIT(5) /**< testFailedSinceLastClear */
#define DTC_ST_TNCTOC BIT(6) /**< testNotCompletedThisOperationCycle */
#define DTC_ST_WIR    BIT(7) /**< warningIndicatorRequested (MIL) */
/** @} */

/** @name Events returned by dtc_report() (bit mask)
 * @{
 */
#define DTC_EVT_FAILED    BIT(0) /**< testFailed 0 -> 1 */
#define DTC_EVT_CONFIRMED BIT(1) /**< confirmedDTC 0 -> 1 */
#define DTC_EVT_PASSED    BIT(2) /**< testFailed 1 -> 0 (healed) */
#define DTC_EVT_AGED      BIT(3) /**< confirmedDTC 1 -> 0 (aged out) */
/** @} */

/** Static definition of a DTC (calibration data). */
struct dtc_def {
	const char *code;
	const char *desc;
	enum dtc_severity severity;
	uint8_t fail_samples; /**< Consecutive failing reports to set testFailed. */
	uint8_t pass_samples; /**< Consecutive passing reports to clear testFailed. */
	uint16_t confirm_ms;  /**< Time testFailed must persist to confirm. */
};

/** Environmental data stored when a DTC fails for the first time. */
struct dtc_freeze_frame {
	uint32_t timestamp_ms;
	int16_t ect_dc;
	uint16_t rpm;
	uint16_t speed_kmh;
	uint16_t oil_kpa;
	uint16_t batt_mv;
	uint8_t throttle_pct;
	uint8_t mode; /**< enum ecu_mode */
};

/** Runtime state of a DTC. */
struct dtc_record {
	uint8_t status;         /**< UDS status byte. */
	int8_t fdc;             /**< Fault detection counter. */
	uint16_t occurrences;   /**< Number of testFailed 0 -> 1 transitions. */
	uint32_t first_fail_ms; /**< First failure since last clear. */
	uint32_t last_fail_ms;  /**< Most recent failing report while failed. */
	uint32_t fail_since_ms; /**< Start of the current failure (maturation). */
	uint32_t healed_ms;     /**< Time of the last testFailed 1 -> 0. */
	bool freeze_valid;
	struct dtc_freeze_frame freeze;
};

/** Reset the fault memory. Call once at boot. */
void dtc_init(void);

/** Clear all DTCs (UDS service 0x14 ClearDiagnosticInformation). */
void dtc_clear_all(void);

/**
 * @brief Report the result of a diagnostic monitor.
 *
 * @param id     DTC to update.
 * @param failed Result of the monitor for this sample.
 * @param now_ms Current time.
 * @param ff     Environmental data, stored on the first failure (may be NULL).
 * @return Bit mask of DTC_EVT_* transitions caused by this report.
 */
uint32_t dtc_report(enum dtc_id id, bool failed, uint32_t now_ms,
		    const struct dtc_freeze_frame *ff);

/** @return Calibration data of a DTC, or NULL if @p id is invalid. */
const struct dtc_def *dtc_def_get(enum dtc_id id);

/** @return DTC id matching @p code (case insensitive), or -1. */
int dtc_find(const char *code);

/** Copy the state of one DTC. @return false if @p id is invalid. */
bool dtc_get(enum dtc_id id, struct dtc_record *out);

/** Copy the whole fault memory atomically. */
void dtc_snapshot(struct dtc_record out[DTC_COUNT]);

/** @return true if any DTC requests the Malfunction Indicator Lamp. */
bool dtc_mil_requested(void);

/** @return Operating mode implied by the currently failed DTCs. */
enum ecu_mode dtc_required_mode(void);

#endif /* ECU_DTC_H_ */
