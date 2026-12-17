/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file sampler.c
 * @brief Periodic acquisition task (highest priority).
 *
 * A k_timer provides the time base; k_timer_status_sync() both blocks until
 * the next period and reports how many periods expired, which directly
 * measures deadline misses. The measured period gives the release jitter.
 */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "health.h"
#include "plant_model.h"
#include "tasks.h"

LOG_MODULE_REGISTER(sampler, LOG_LEVEL_INF);

#define STACK_SIZE 2048

K_MSGQ_DEFINE(sample_q, sizeof(struct ecu_sample), CONFIG_ECU_SAMPLE_QUEUE_DEPTH, 4);
K_TIMER_DEFINE(sample_timer, NULL, NULL);

K_THREAD_STACK_DEFINE(sampler_stack, STACK_SIZE);
static struct k_thread sampler_thread_data;

static void sampler_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	const float dt_s = CONFIG_ECU_SAMPLE_PERIOD_MS / 1000.0f;
	int wdt = health_wdt_register("sampler");
	uint32_t seq = 0;
	uint64_t last_cycles;

	plant_init();
	k_timer_start(&sample_timer, K_MSEC(CONFIG_ECU_SAMPLE_PERIOD_MS),
		      K_MSEC(CONFIG_ECU_SAMPLE_PERIOD_MS));
	k_timer_status_sync(&sample_timer);
	last_cycles = k_cycle_get_64();

	while (true) {
		uint32_t expired = k_timer_status_sync(&sample_timer);
		uint64_t now_cycles = k_cycle_get_64();
		uint32_t period_us = (uint32_t)k_cyc_to_us_floor64(now_cycles - last_cycles);

		last_cycles = now_cycles;
		health_record_cycle(period_us, expired > 1 ? expired - 1 : 0);

		plant_step(dt_s, diagnostics_mode());

		struct ecu_sample s;

		plant_read_sensors(&s);
		s.seq = seq++;
		s.timestamp_ms = k_uptime_get_32();

		if (k_msgq_put(&sample_q, &s, K_NO_WAIT) != 0) {
			health_record_overrun(); /* consumer is late: drop, never block */
		}
		health_record_queue(k_msgq_num_used_get(&sample_q));
		health_wdt_feed(wdt);
	}
}

void sampler_start(void)
{
	k_tid_t tid = k_thread_create(&sampler_thread_data, sampler_stack,
				      K_THREAD_STACK_SIZEOF(sampler_stack), sampler_thread, NULL,
				      NULL, NULL, SAMPLER_PRIO, 0, K_NO_WAIT);

	k_thread_name_set(tid, "sampler");
}
