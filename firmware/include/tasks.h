/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file tasks.h
 * @brief Real-time tasks and the data they publish.
 *
 * Task set (higher priority first):
 *
 * | Task       | Prio | Trigger              | Role                               |
 * |------------|------|----------------------|------------------------------------|
 * | sampler    | 2    | k_timer, 100 ms      | Plant step + sensor acquisition    |
 * | diag       | 3    | sample_q (k_msgq)    | Validation, monitors, DTCs, mode   |
 * | telemetry  | 8    | evt_q + 50 ms poll   | JSON telemetry to the dashboard    |
 * | shell      | low  | UART RX              | Service / diagnostic commands      |
 */
#ifndef ECU_TASKS_H_
#define ECU_TASKS_H_

#include <zephyr/kernel.h>

#include "ecu_types.h"

#define SAMPLER_PRIO   2
#define DIAG_PRIO      3
#define TELEMETRY_PRIO 8

/** Queue carrying raw samples from the sampler to diagnostics. */
extern struct k_msgq sample_q;

/** ECU state published by the diagnostics task. */
struct ecu_status {
	struct ecu_sample sample; /**< Validated sample (substitute values applied). */
	bool ect_valid;           /**< false while the ECT substitute value is used. */
	enum ecu_mode mode;
	bool mil;                 /**< Malfunction Indicator Lamp. */
	uint32_t processed;       /**< Samples processed by diagnostics. */
};

void sampler_start(void);
void diagnostics_start(void);
void telemetry_start(void);

/** Copy the latest ECU status. */
void diagnostics_get_status(struct ecu_status *out);

/** Lock-free read of the current mode (used by the sampler). */
enum ecu_mode diagnostics_mode(void);

/** Clear the fault memory and notify the dashboard. */
void diagnostics_clear_dtcs(void);

/* ---- Telemetry events ---------------------------------------------------- */

enum ecu_event_kind {
	EVT_DTC = 0,   /**< id = dtc_id, arg = DTC_EVT_* mask, a = status */
	EVT_MODE,      /**< a = old mode, b = new mode */
	EVT_FAULT,     /**< id = fault_id, arg = duration ms */
	EVT_FAULT_CLR, /**< all faults cleared */
	EVT_WDT,       /**< id = watchdog channel */
	EVT_DTC_CLR,   /**< fault memory cleared */
	EVT_PROFILE,   /**< id = drive_profile */
};

struct ecu_event {
	uint32_t t;
	uint32_t arg;
	uint8_t kind;
	uint8_t id;
	uint8_t a;
	uint8_t b;
};

/** Queue an event for the telemetry task. ISR safe. */
void telemetry_post(uint8_t kind, uint8_t id, uint8_t a, uint8_t b, uint32_t arg);

#endif /* ECU_TASKS_H_ */
