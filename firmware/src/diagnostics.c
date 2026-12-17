/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file diagnostics.c
 * @brief Diagnostic task: signal validation, monitors, DTCs and ECU mode.
 *
 * For every sample:
 *  1. Electrical range check of the ECT signal; when invalid the fail-safe
 *     substitute value is used and dependent monitors are inhibited.
 *  2. Each monitor evaluates its condition with hysteresis and enable
 *     conditions (e.g. oil pressure is only checked with the engine running).
 *  3. Results go to the DTC manager, which debounces and matures them.
 *  4. The ECU mode (NORMAL / DEGRADED / LIMP_HOME) follows the failed DTCs
 *     and is fed back to the vehicle (torque and rpm limitation).
 */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include "dtc.h"
#include "ect_sensor.h"
#include "fault_inject.h"
#include "health.h"
#include "tasks.h"

LOG_MODULE_REGISTER(diag, LOG_LEVEL_INF);

#define STACK_SIZE 2048

/* ---- Monitor thresholds (calibration) -------------------------------------- */
#define ENGINE_RUNNING_RPM 500
#define ECT_HOT_ON_DC      1120 /* 112.0 degC */
#define ECT_HOT_OFF_DC     1050
#define RPM_OVER_ON        6200
#define RPM_OVER_OFF       6000
#define OIL_LOW_ON_KPA     50
#define OIL_LOW_OFF_KPA    70
#define BATT_LOW_ON_MV     11800
#define BATT_LOW_OFF_MV    12200
#define BATT_HIGH_ON_MV    15500
#define BATT_HIGH_OFF_MV   15000

K_THREAD_STACK_DEFINE(diag_stack, STACK_SIZE);
static struct k_thread diag_thread_data;

static K_MUTEX_DEFINE(status_lock);
static struct ecu_status status;
static atomic_t current_mode = ATOMIC_INIT(ECU_MODE_NORMAL);

/* Hysteresis states of the monitors. */
static struct {
	bool ect_hot;
	bool overspeed;
	bool oil_low;
	bool batt_low;
	bool batt_high;
} mon;

static bool above(bool *state, int32_t v, int32_t on, int32_t off)
{
	*state = *state ? (v > off) : (v > on);
	return *state;
}

static bool below(bool *state, int32_t v, int32_t on, int32_t off)
{
	*state = *state ? (v < off) : (v < on);
	return *state;
}

static void report(enum dtc_id id, bool failed, const struct ecu_sample *s,
		   const struct dtc_freeze_frame *ff)
{
	uint32_t ev = dtc_report(id, failed, s->timestamp_ms, ff);

	if (ev == 0) {
		return;
	}

	const struct dtc_def *def = dtc_def_get(id);
	struct dtc_record rec;

	dtc_get(id, &rec);
	if (ev & DTC_EVT_FAILED) {
		LOG_WRN("DTC %s failed: %s", def->code, def->desc);
	}
	if (ev & DTC_EVT_CONFIRMED) {
		LOG_WRN("DTC %s confirmed (MIL on)", def->code);
	}
	if (ev & DTC_EVT_PASSED) {
		LOG_INF("DTC %s healed", def->code);
	}
	if (ev & DTC_EVT_AGED) {
		LOG_INF("DTC %s aged out of fault memory", def->code);
	}
	telemetry_post(EVT_DTC, (uint8_t)id, rec.status, 0, ev);
}

static void process(struct ecu_sample *s)
{
	enum ecu_mode mode = (enum ecu_mode)atomic_get(&current_mode);
	bool running = s->rpm > ENGINE_RUNNING_RPM;

	/* 1. Signal validation and substitution. */
	bool ect_valid = ect_mv_valid(s->ect_mv);

	s->ect_dc = ect_valid ? ect_mv_to_dc(s->ect_mv) : ECT_SUBSTITUTE_DC;

	const struct dtc_freeze_frame ff = {
		.timestamp_ms = s->timestamp_ms,
		.ect_dc = s->ect_dc,
		.rpm = s->rpm,
		.speed_kmh = s->speed_kmh,
		.oil_kpa = s->oil_kpa,
		.batt_mv = s->batt_mv,
		.throttle_pct = s->throttle_pct,
		.mode = (uint8_t)mode,
	};

	/* 2-3. Monitors. A monitor that is not enabled does not report. */
	report(DTC_P0118, s->ect_mv > ECT_MV_MAX, s, &ff);
	if (ect_valid) {
		report(DTC_P0217, above(&mon.ect_hot, s->ect_dc, ECT_HOT_ON_DC, ECT_HOT_OFF_DC), s,
		       &ff);
	}
	report(DTC_P0219, above(&mon.overspeed, s->rpm, RPM_OVER_ON, RPM_OVER_OFF), s, &ff);
	if (running) {
		report(DTC_P0524, below(&mon.oil_low, s->oil_kpa, OIL_LOW_ON_KPA, OIL_LOW_OFF_KPA),
		       s, &ff);
		report(DTC_P0562,
		       below(&mon.batt_low, s->batt_mv, BATT_LOW_ON_MV, BATT_LOW_OFF_MV), s, &ff);
	}
	report(DTC_P0563, above(&mon.batt_high, s->batt_mv, BATT_HIGH_ON_MV, BATT_HIGH_OFF_MV), s,
	       &ff);
	report(DTC_P0606, health_wdt_take_expired(), s, &ff);

	/* 4. Mode management. */
	enum ecu_mode new_mode = dtc_required_mode();

	if (new_mode != mode) {
		atomic_set(&current_mode, new_mode);
		LOG_WRN("ECU mode %s -> %s", ecu_mode_name(mode), ecu_mode_name(new_mode));
		telemetry_post(EVT_MODE, 0, (uint8_t)mode, (uint8_t)new_mode, 0);
	}

	k_mutex_lock(&status_lock, K_FOREVER);
	status.sample = *s;
	status.ect_valid = ect_valid;
	status.mode = new_mode;
	status.mil = dtc_mil_requested();
	status.processed++;
	k_mutex_unlock(&status_lock);
}

static void diag_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	int wdt = health_wdt_register("diag");

	while (true) {
		struct ecu_sample s;
		uint32_t hang_ms;
		int rc = k_msgq_get(&sample_q, &s, K_MSEC(CONFIG_ECU_WDT_TIMEOUT_MS / 2));

		health_wdt_feed(wdt);

		if (fault_take(FAULT_TASK_HANG, &hang_ms)) {
			/* Simulated software defect: the task stops feeding its watchdog. */
			LOG_WRN("diag task hanging for %u ms", hang_ms);
			k_msleep(hang_ms);
			continue;
		}
		if (rc != 0) {
			health_record_diag_timeout();
			continue;
		}
		process(&s);
	}
}

void diagnostics_start(void)
{
	k_tid_t tid = k_thread_create(&diag_thread_data, diag_stack,
				      K_THREAD_STACK_SIZEOF(diag_stack), diag_thread, NULL, NULL,
				      NULL, DIAG_PRIO, 0, K_NO_WAIT);

	k_thread_name_set(tid, "diag");
}

void diagnostics_get_status(struct ecu_status *out)
{
	k_mutex_lock(&status_lock, K_FOREVER);
	*out = status;
	k_mutex_unlock(&status_lock);
}

enum ecu_mode diagnostics_mode(void)
{
	return (enum ecu_mode)atomic_get(&current_mode);
}

void diagnostics_clear_dtcs(void)
{
	dtc_clear_all();
	LOG_INF("fault memory cleared");
	telemetry_post(EVT_DTC_CLR, 0, 0, 0, 0);
}
