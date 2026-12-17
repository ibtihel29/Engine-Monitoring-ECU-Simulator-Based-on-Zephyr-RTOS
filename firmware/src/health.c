/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file health.c
 * @brief Task watchdog (task_wdt) and real-time timing statistics.
 */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/task_wdt/task_wdt.h>

#include "health.h"
#include "tasks.h"

LOG_MODULE_REGISTER(health, LOG_LEVEL_INF);

#define N_CHANNELS CONFIG_TASK_WDT_CHANNELS

static const char *channel_name[N_CHANNELS];
static atomic_t tripped;        /* one bit per channel, set until the task feeds again */
static atomic_t expired_flag;   /* consumed by diagnostics to report P0606 */
static atomic_t wdt_expirations;

static struct k_spinlock stats_lock;
static struct health_stats stats;
static uint64_t jitter_sum_us;

/*
 * Called from the task_wdt timer (interrupt context). task_wdt keeps calling
 * it while the channel stays expired, so only the first call of an episode
 * is counted.
 */
static void wdt_expired(int channel, void *user_data)
{
	ARG_UNUSED(user_data);

	if (channel < 0 || channel >= N_CHANNELS ||
	    atomic_test_and_set_bit(&tripped, channel)) {
		return;
	}
	atomic_inc(&wdt_expirations);
	atomic_set(&expired_flag, 1);
	LOG_ERR("watchdog expired: task '%s' missed its deadline", health_wdt_name(channel));
	telemetry_post(EVT_WDT, (uint8_t)channel, 0, 0, 0);
}

int health_init(void)
{
	stats.period_us = CONFIG_ECU_SAMPLE_PERIOD_MS * USEC_PER_MSEC;
	return task_wdt_init(NULL); /* software only, no hardware fallback */
}

int health_wdt_register(const char *task_name)
{
	int ch = task_wdt_add(CONFIG_ECU_WDT_TIMEOUT_MS, wdt_expired, NULL);

	if (ch >= 0 && ch < N_CHANNELS) {
		channel_name[ch] = task_name;
		LOG_INF("task '%s' supervised by watchdog channel %d (%d ms)", task_name, ch,
			CONFIG_ECU_WDT_TIMEOUT_MS);
	} else {
		LOG_ERR("cannot register '%s' with the watchdog (%d)", task_name, ch);
	}
	return ch;
}

void health_wdt_feed(int channel)
{
	if (channel < 0) {
		return;
	}
	task_wdt_feed(channel);
	if (atomic_test_and_clear_bit(&tripped, channel)) {
		LOG_WRN("task '%s' recovered", health_wdt_name(channel));
	}
}

const char *health_wdt_name(int channel)
{
	if (channel < 0 || channel >= N_CHANNELS || channel_name[channel] == NULL) {
		return "?";
	}
	return channel_name[channel];
}

bool health_wdt_take_expired(void)
{
	return atomic_cas(&expired_flag, 1, 0);
}

void health_record_cycle(uint32_t measured_period_us, uint32_t missed)
{
	K_SPINLOCK(&stats_lock) {
		uint32_t err = (measured_period_us > stats.period_us)
				       ? measured_period_us - stats.period_us
				       : stats.period_us - measured_period_us;

		stats.cycles++;
		stats.deadline_misses += missed;
		/* A missed period is accounted for separately, not as jitter. */
		if (missed == 0) {
			jitter_sum_us += err;
			stats.jitter_max_us = MAX(stats.jitter_max_us, err);
			stats.jitter_avg_us = (uint32_t)(jitter_sum_us / stats.cycles);
		}
	}
}

void health_record_overrun(void)
{
	K_SPINLOCK(&stats_lock) {
		stats.overruns++;
	}
}

void health_record_queue(uint32_t used)
{
	K_SPINLOCK(&stats_lock) {
		stats.queue_hwm = MAX(stats.queue_hwm, used);
	}
}

void health_record_diag_timeout(void)
{
	K_SPINLOCK(&stats_lock) {
		stats.diag_timeouts++;
	}
}

void health_record_event_drop(void)
{
	K_SPINLOCK(&stats_lock) {
		stats.event_drops++;
	}
}

void health_get(struct health_stats *out)
{
	K_SPINLOCK(&stats_lock) {
		*out = stats;
	}
	out->wdt_expirations = (uint32_t)atomic_get(&wdt_expirations);
}

void health_reset_timing(void)
{
	K_SPINLOCK(&stats_lock) {
		stats.cycles = 0;
		stats.jitter_avg_us = 0;
		stats.jitter_max_us = 0;
		stats.deadline_misses = 0;
		stats.overruns = 0;
		stats.queue_hwm = 0;
		jitter_sum_us = 0;
	}
}
