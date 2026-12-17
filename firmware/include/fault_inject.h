/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file fault_inject.h
 * @brief Fault injection, used to exercise the diagnostic monitors.
 *
 * Faults act on the plant model (physical failures) or on the ECU software
 * itself (task hang), never directly on the DTCs: every DTC must be detected
 * by its monitor, exactly as on a hardware-in-the-loop test bench.
 */
#ifndef ECU_FAULT_INJECT_H_
#define ECU_FAULT_INJECT_H_

#include <stdbool.h>
#include <stdint.h>

enum fault_id {
	FAULT_OVERHEAT = 0, /**< Water pump failure. */
	FAULT_OIL_LEAK,     /**< Oil pump failure / leak. */
	FAULT_ALTERNATOR,   /**< Alternator not charging. */
	FAULT_REGULATOR,    /**< Voltage regulator failure (over-voltage). */
	FAULT_OVERREV,      /**< Missed gear shift (engine overspeed). */
	FAULT_ECT_OPEN,     /**< ECT sensor wire open. */
	FAULT_TASK_HANG,    /**< Diagnostic task stops responding. */
	FAULT_COUNT
};

/** Activate a fault for @p duration_ms milliseconds. */
void fault_inject(enum fault_id id, uint32_t duration_ms);

/** Deactivate every fault. */
void fault_clear_all(void);

/** @return true while the fault is active. */
bool fault_active(enum fault_id id);

/**
 * @brief Consume a one-shot fault.
 * @param[out] remaining_ms Remaining duration of the fault.
 * @return true if the fault was active (it is now cleared).
 */
bool fault_take(enum fault_id id, uint32_t *remaining_ms);

/** @return Fault id matching @p name, or -1. */
int fault_find(const char *name);

const char *fault_name(enum fault_id id);
const char *fault_desc(enum fault_id id);

#endif /* ECU_FAULT_INJECT_H_ */
