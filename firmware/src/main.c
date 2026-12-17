/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file main.c
 * @brief Automotive ECU monitor - system start-up.
 *
 * Initialises the fault memory and the task watchdog, then starts the
 * real-time tasks. See include/tasks.h for the task set.
 */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "dtc.h"
#include "health.h"
#include "tasks.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

#ifndef ECU_FW_VERSION
#define ECU_FW_VERSION "dev"
#endif

int main(void)
{
	LOG_INF("ECU monitor v%s on %s", ECU_FW_VERSION, CONFIG_BOARD);

	dtc_init();

	int rc = health_init();

	if (rc != 0) {
		LOG_ERR("task watchdog init failed (%d)", rc);
		return rc;
	}

	/* Consumers first, so no early sample or event is lost. */
	telemetry_start();
	diagnostics_start();
	sampler_start();

	LOG_INF("tasks started, type 'ecu' in the shell for commands");
	return 0;
}
