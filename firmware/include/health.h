/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file health.h
 * @brief Run-time health supervision: task watchdog and timing statistics.
 */
#ifndef ECU_HEALTH_H_
#define ECU_HEALTH_H_

#include <stdbool.h>
#include <stdint.h>

/** Timing and supervision counters. */
struct health_stats {
	uint32_t cycles;          /**< Acquisition cycles executed. */
	uint32_t period_us;       /**< Nominal acquisition period. */
	uint32_t jitter_avg_us;   /**< Mean absolute period error. */
	uint32_t jitter_max_us;   /**< Worst absolute period error. */
	uint32_t deadline_misses; /**< Timer periods elapsed without a sample. */
	uint32_t overruns;        /**< Samples dropped because the queue was full. */
	uint32_t queue_hwm;       /**< Sample queue high-water mark. */
	uint32_t wdt_expirations; /**< Task watchdog expirations. */
	uint32_t diag_timeouts;   /**< Diagnostics waited too long for a sample. */
	uint32_t event_drops;     /**< Telemetry events dropped. */
};

/** Initialise the task watchdog. Must run before any task registers. */
int health_init(void);

/** Register the calling task with the watchdog. @return channel id or < 0. */
int health_wdt_register(const char *task_name);

/** Feed the watchdog channel of the calling task. */
void health_wdt_feed(int channel);

/** @return Name of the task owning @p channel. */
const char *health_wdt_name(int channel);

/** @return true once after any watchdog expiry (consumed by diagnostics). */
bool health_wdt_take_expired(void);

void health_record_cycle(uint32_t measured_period_us, uint32_t missed);
void health_record_overrun(void);
void health_record_queue(uint32_t used);
void health_record_diag_timeout(void);
void health_record_event_drop(void);

void health_get(struct health_stats *out);
void health_reset_timing(void);

#endif /* ECU_HEALTH_H_ */
