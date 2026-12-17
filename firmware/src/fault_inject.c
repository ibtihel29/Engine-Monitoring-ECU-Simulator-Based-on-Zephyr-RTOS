/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file fault_inject.c
 * @brief Time-limited fault injection.
 */
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "fault_inject.h"
#include "tasks.h"

LOG_MODULE_REGISTER(fault, LOG_LEVEL_INF);

static const struct {
	const char *name;
	const char *desc;
} faults[FAULT_COUNT] = {
	[FAULT_OVERHEAT] = {"overheat", "Water pump failure -> coolant over-temperature"},
	[FAULT_OIL_LEAK] = {"oil_leak", "Oil pump failure -> low oil pressure"},
	[FAULT_ALTERNATOR] = {"alternator", "Alternator not charging -> low voltage"},
	[FAULT_REGULATOR] = {"regulator", "Regulator failure -> over-voltage"},
	[FAULT_OVERREV] = {"overrev", "Missed gear shift -> engine overspeed"},
	[FAULT_ECT_OPEN] = {"ect_open", "Coolant temp sensor wire open"},
	[FAULT_TASK_HANG] = {"hang", "Diagnostic task hang -> watchdog timeout"},
};

static int64_t expiry_ms[FAULT_COUNT];
static struct k_spinlock lock;

void fault_inject(enum fault_id id, uint32_t duration_ms)
{
	if ((unsigned int)id >= FAULT_COUNT) {
		return;
	}
	K_SPINLOCK(&lock) {
		expiry_ms[id] = k_uptime_get() + duration_ms;
	}
	LOG_WRN("fault injected: %s for %u ms", faults[id].name, duration_ms);
	telemetry_post(EVT_FAULT, (uint8_t)id, 0, 0, duration_ms);
}

void fault_clear_all(void)
{
	K_SPINLOCK(&lock) {
		memset(expiry_ms, 0, sizeof(expiry_ms));
	}
	LOG_INF("all injected faults cleared");
	telemetry_post(EVT_FAULT_CLR, 0, 0, 0, 0);
}

bool fault_active(enum fault_id id)
{
	bool active = false;

	if ((unsigned int)id >= FAULT_COUNT) {
		return false;
	}
	K_SPINLOCK(&lock) {
		active = expiry_ms[id] > k_uptime_get();
	}
	return active;
}

bool fault_take(enum fault_id id, uint32_t *remaining_ms)
{
	bool active = false;

	if ((unsigned int)id >= FAULT_COUNT) {
		return false;
	}
	K_SPINLOCK(&lock) {
		int64_t left = expiry_ms[id] - k_uptime_get();

		if (left > 0) {
			active = true;
			*remaining_ms = (uint32_t)left;
		}
		expiry_ms[id] = 0;
	}
	return active;
}

int fault_find(const char *name)
{
	for (int i = 0; i < FAULT_COUNT; i++) {
		if (strcmp(name, faults[i].name) == 0) {
			return i;
		}
	}
	return -1;
}

const char *fault_name(enum fault_id id)
{
	return ((unsigned int)id < FAULT_COUNT) ? faults[id].name : "?";
}

const char *fault_desc(enum fault_id id)
{
	return ((unsigned int)id < FAULT_COUNT) ? faults[id].desc : "?";
}
