/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file telemetry.c
 * @brief Lowest-priority real-time task: JSON Lines telemetry stream.
 *
 * Every message is one line holding one JSON object with a "type" field
 * (see docs/PROTOCOL.md). Messages are built in a buffer and printed in a
 * single call so lines are never interleaved.
 */
#include <stdarg.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/printk.h>
#include <zephyr/version.h>

#include "dtc.h"
#include "fault_inject.h"
#include "health.h"
#include "plant_model.h"
#include "tasks.h"

LOG_MODULE_REGISTER(telemetry, LOG_LEVEL_INF);

#define STACK_SIZE   3072
#define BUF_SIZE     2048
#define POLL_MS      50
#define EVENT_Q_SIZE 32

#ifndef ECU_FW_VERSION
#define ECU_FW_VERSION "dev"
#endif

K_MSGQ_DEFINE(evt_q, sizeof(struct ecu_event), EVENT_Q_SIZE, 4);
K_THREAD_STACK_DEFINE(telemetry_stack, STACK_SIZE);
static struct k_thread telemetry_thread_data;

/* ---- Minimal JSON line builder --------------------------------------------- */

static char buf[BUF_SIZE];
static size_t len;

static void jb_begin(const char *type, uint32_t t)
{
	len = snprintk(buf, sizeof(buf), "{\"type\":\"%s\",\"t\":%u", type, t);
}

static void jb_add(const char *fmt, ...)
{
	va_list ap;

	if (len >= sizeof(buf)) {
		return;
	}
	va_start(ap, fmt);
	len += vsnprintk(buf + len, sizeof(buf) - len, fmt, ap);
	va_end(ap);
}

static void jb_end(void)
{
	if (len + 2 >= sizeof(buf)) {
		LOG_ERR("telemetry line truncated");
		return;
	}
	buf[len++] = '}';
	buf[len] = '\0';
	printk("%s\n", buf);
}

static const char *sev_name(enum dtc_severity sev)
{
	return sev == DTC_SEV_CRITICAL ? "critical" : "warning";
}

/* ---- Messages -------------------------------------------------------------- */

static void emit_boot(void)
{
	jb_begin("boot", k_uptime_get_32());
	jb_add(",\"fw\":\"%s\",\"zephyr\":\"%s\",\"board\":\"%s\"", ECU_FW_VERSION,
	       KERNEL_VERSION_STRING, CONFIG_BOARD);
	jb_add(",\"period_ms\":%d,\"wdt_ms\":%d,\"aging_ms\":%d", CONFIG_ECU_SAMPLE_PERIOD_MS,
	       CONFIG_ECU_WDT_TIMEOUT_MS, CONFIG_ECU_DTC_AGING_MS);
	jb_end();
}

static void emit_sample(void)
{
	struct ecu_status st;

	diagnostics_get_status(&st);
	if (st.processed == 0) {
		return;
	}

	const struct ecu_sample *s = &st.sample;

	jb_begin("sample", s->timestamp_ms);
	jb_add(",\"seq\":%u,\"rpm\":%u,\"speed\":%u,\"gear\":%u,\"tps\":%u", s->seq, s->rpm,
	       s->speed_kmh, s->gear, s->throttle_pct);
	jb_add(",\"ect\":%d,\"ect_mv\":%u,\"ect_ok\":%d,\"oil\":%u,\"batt\":%u", s->ect_dc,
	       s->ect_mv, st.ect_valid, s->oil_kpa, s->batt_mv);
	jb_add(",\"mode\":\"%s\",\"mil\":%d,\"profile\":\"%s\"", ecu_mode_name(st.mode), st.mil,
	       plant_profile_name(plant_get_profile()));
	jb_end();
}

static void emit_dtc_table(void)
{
	static struct dtc_record recs[DTC_COUNT];

	dtc_snapshot(recs);
	jb_begin("dtc_table", k_uptime_get_32());
	jb_add(",\"mil\":%d,\"dtcs\":[", dtc_mil_requested());
	for (int i = 0; i < DTC_COUNT; i++) {
		const struct dtc_def *d = dtc_def_get(i);
		const struct dtc_record *r = &recs[i];

		jb_add("%s{\"code\":\"%s\",\"desc\":\"%s\",\"sev\":\"%s\",\"st\":%u,\"fdc\":%d,"
		       "\"occ\":%u,\"first\":%u,\"last\":%u",
		       i ? "," : "", d->code, d->desc, sev_name(d->severity), r->status, r->fdc,
		       r->occurrences, r->first_fail_ms, r->last_fail_ms);
		if (r->freeze_valid) {
			const struct dtc_freeze_frame *f = &r->freeze;

			jb_add(",\"ff\":{\"t\":%u,\"ect\":%d,\"rpm\":%u,\"speed\":%u,\"oil\":%u,"
			       "\"batt\":%u,\"tps\":%u,\"mode\":\"%s\"}",
			       f->timestamp_ms, f->ect_dc, f->rpm, f->speed_kmh, f->oil_kpa,
			       f->batt_mv, f->throttle_pct, ecu_mode_name(f->mode));
		}
		jb_add("}");
	}
	jb_add("]");
	jb_end();
}

struct thread_walk {
	int count;
};

static void add_thread(const struct k_thread *cthread, void *user_data)
{
	struct thread_walk *walk = user_data;
	struct k_thread *thread = (struct k_thread *)cthread;
	size_t unused = 0;
	const char *name = k_thread_name_get(thread);

	if (k_thread_stack_space_get(thread, &unused) != 0) {
		return;
	}
	jb_add("%s{\"name\":\"%s\",\"prio\":%d,\"stack\":%u,\"used\":%u}", walk->count ? "," : "",
	       (name && name[0]) ? name : "?", k_thread_priority_get(thread),
	       (unsigned int)thread->stack_info.size,
	       (unsigned int)(thread->stack_info.size - unused));
	walk->count++;
}

static void emit_health(void)
{
	struct health_stats h;
	struct thread_walk walk = {0};

	health_get(&h);
	jb_begin("health", k_uptime_get_32());
	jb_add(",\"cycles\":%u,\"period_us\":%u,\"jit_avg_us\":%u,\"jit_max_us\":%u", h.cycles,
	       h.period_us, h.jitter_avg_us, h.jitter_max_us);
	jb_add(",\"miss\":%u,\"overruns\":%u,\"q_hwm\":%u,\"q_depth\":%d,\"wdt\":%u,"
	       "\"diag_to\":%u,\"evt_drop\":%u",
	       h.deadline_misses, h.overruns, h.queue_hwm, CONFIG_ECU_SAMPLE_QUEUE_DEPTH,
	       h.wdt_expirations, h.diag_timeouts, h.event_drops);
	jb_add(",\"threads\":[");
	k_thread_foreach_unlocked(add_thread, &walk);
	jb_add("]");
	jb_end();
}

static void emit_event(const struct ecu_event *e)
{
	static const char *const evt_names[] = {"FAILED", "CONFIRMED", "PASSED", "AGED"};

	switch (e->kind) {
	case EVT_DTC: {
		const struct dtc_def *d = dtc_def_get(e->id);

		for (int bit = 0; bit < ARRAY_SIZE(evt_names); bit++) {
			if (!(e->arg & BIT(bit))) {
				continue;
			}
			jb_begin("dtc_event", e->t);
			jb_add(",\"code\":\"%s\",\"desc\":\"%s\",\"sev\":\"%s\",\"event\":\"%s\","
			       "\"st\":%u",
			       d->code, d->desc, sev_name(d->severity), evt_names[bit], e->a);
			jb_end();
		}
		break;
	}
	case EVT_MODE:
		jb_begin("mode", e->t);
		jb_add(",\"from\":\"%s\",\"to\":\"%s\"", ecu_mode_name(e->a), ecu_mode_name(e->b));
		jb_end();
		break;
	case EVT_FAULT:
		jb_begin("fault", e->t);
		jb_add(",\"name\":\"%s\",\"desc\":\"%s\",\"duration_ms\":%u", fault_name(e->id),
		       fault_desc(e->id), e->arg);
		jb_end();
		break;
	case EVT_FAULT_CLR:
		jb_begin("fault_clear", e->t);
		jb_end();
		break;
	case EVT_WDT:
		jb_begin("wdt", e->t);
		jb_add(",\"task\":\"%s\"", health_wdt_name(e->id));
		jb_end();
		break;
	case EVT_DTC_CLR:
		jb_begin("dtc_clear", e->t);
		jb_end();
		break;
	case EVT_PROFILE:
		jb_begin("profile", e->t);
		jb_add(",\"profile\":\"%s\"", plant_profile_name(e->id));
		jb_end();
		break;
	default:
		break;
	}
}

/* ---- Task ------------------------------------------------------------------ */

void telemetry_post(uint8_t kind, uint8_t id, uint8_t a, uint8_t b, uint32_t arg)
{
	struct ecu_event e = {
		.t = k_uptime_get_32(), .arg = arg, .kind = kind, .id = id, .a = a, .b = b,
	};

	if (k_msgq_put(&evt_q, &e, K_NO_WAIT) != 0) {
		health_record_event_drop();
	}
}

static void telemetry_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	int wdt = health_wdt_register("telemetry");
	int64_t next_sample = k_uptime_get();
	int64_t next_health = next_sample + CONFIG_ECU_HEALTH_PERIOD_MS;
	bool table_dirty = true;

	emit_boot();

	while (true) {
		struct ecu_event e;

		/* Sleep until an event arrives or the poll period elapses. */
		if (k_msgq_get(&evt_q, &e, K_MSEC(POLL_MS)) == 0) {
			do {
				emit_event(&e);
				table_dirty |= (e.kind == EVT_DTC || e.kind == EVT_DTC_CLR);
			} while (k_msgq_get(&evt_q, &e, K_NO_WAIT) == 0);
		}

		int64_t now = k_uptime_get();

		if (now >= next_sample) {
			next_sample += CONFIG_ECU_TELEMETRY_PERIOD_MS;
			emit_sample();
		}
		if (now >= next_health) {
			next_health += CONFIG_ECU_HEALTH_PERIOD_MS;
			emit_health();
			table_dirty = true; /* periodic resync for late dashboard clients */
		}
		if (table_dirty) {
			emit_dtc_table();
			table_dirty = false;
		}
		health_wdt_feed(wdt);
	}
}

void telemetry_start(void)
{
	k_tid_t tid = k_thread_create(&telemetry_thread_data, telemetry_stack,
				      K_THREAD_STACK_SIZEOF(telemetry_stack), telemetry_thread,
				      NULL, NULL, NULL, TELEMETRY_PRIO, 0, K_NO_WAIT);

	k_thread_name_set(tid, "telemetry");
}
