/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file shell_cmds.c
 * @brief Service shell: "ecu status | dtc | fault | profile | stats".
 */
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "dtc.h"
#include "fault_inject.h"
#include "health.h"
#include "plant_model.h"
#include "tasks.h"

/* ---- ecu status ------------------------------------------------------------ */

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct ecu_status st;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	diagnostics_get_status(&st);

	const struct ecu_sample *s = &st.sample;

	shell_print(sh, "Mode          : %s   MIL: %s", ecu_mode_name(st.mode),
		    st.mil ? "ON" : "off");
	shell_print(sh, "Profile       : %s", plant_profile_name(plant_get_profile()));
	shell_print(sh, "Engine speed  : %u rpm (gear %u, throttle %u %%)", s->rpm, s->gear,
		    s->throttle_pct);
	shell_print(sh, "Vehicle speed : %u km/h", s->speed_kmh);
	shell_print(sh, "Coolant temp  : %d.%d C (%u mV)%s", s->ect_dc / 10, abs(s->ect_dc % 10),
		    s->ect_mv, st.ect_valid ? "" : "  [SUBSTITUTE VALUE]");
	shell_print(sh, "Oil pressure  : %u.%02u bar", s->oil_kpa / 100, s->oil_kpa % 100);
	shell_print(sh, "Battery       : %u.%02u V", s->batt_mv / 1000, (s->batt_mv % 1000) / 10);
	return 0;
}

/* ---- ecu dtc ---------------------------------------------------------------- */

static void print_status_bits(const struct shell *sh, uint8_t st)
{
	shell_print(sh, "  status 0x%02X : %s%s%s%s%s%s", st, (st & DTC_ST_TF) ? "TF " : "",
		    (st & DTC_ST_TFTOC) ? "TFTOC " : "", (st & DTC_ST_PDTC) ? "PDTC " : "",
		    (st & DTC_ST_CDTC) ? "CDTC " : "", (st & DTC_ST_TFSLC) ? "TFSLC " : "",
		    (st & DTC_ST_WIR) ? "WIR" : "");
}

static int cmd_dtc_list(const struct shell *sh, size_t argc, char **argv)
{
	static struct dtc_record recs[DTC_COUNT];
	bool all = (argc > 1 && strcmp(argv[1], "all") == 0);
	int shown = 0;

	dtc_snapshot(recs);
	shell_print(sh, "CODE   STATUS  FDC   OCC  SEV       DESCRIPTION");
	for (int i = 0; i < DTC_COUNT; i++) {
		const struct dtc_def *d = dtc_def_get(i);
		const struct dtc_record *r = &recs[i];

		if (!all && !(r->status & (DTC_ST_TF | DTC_ST_PDTC | DTC_ST_CDTC))) {
			continue;
		}
		shell_print(sh, "%s  0x%02X   %4d  %3u  %-8s  %s", d->code, r->status, r->fdc,
			    r->occurrences, d->severity == DTC_SEV_CRITICAL ? "critical" : "warning",
			    d->desc);
		shown++;
	}
	if (shown == 0) {
		shell_print(sh, "(no stored DTC - use 'ecu dtc list all')");
	}
	return 0;
}

static int cmd_dtc_info(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);

	int id = dtc_find(argv[1]);
	struct dtc_record r;

	if (id < 0) {
		shell_error(sh, "unknown DTC '%s'", argv[1]);
		return -EINVAL;
	}
	dtc_get(id, &r);

	const struct dtc_def *d = dtc_def_get(id);

	shell_print(sh, "%s - %s", d->code, d->desc);
	print_status_bits(sh, r.status);
	shell_print(sh, "  FDC %d, occurrences %u", r.fdc, r.occurrences);
	if (!r.freeze_valid) {
		shell_print(sh, "  no freeze frame");
		return 0;
	}

	const struct dtc_freeze_frame *f = &r.freeze;

	shell_print(sh, "  freeze frame @ %u ms:", f->timestamp_ms);
	shell_print(sh, "    ECT %d.%d C, %u rpm, %u km/h, throttle %u %%", f->ect_dc / 10,
		    abs(f->ect_dc % 10), f->rpm, f->speed_kmh, f->throttle_pct);
	shell_print(sh, "    oil %u kPa, battery %u mV, mode %s", f->oil_kpa, f->batt_mv,
		    ecu_mode_name(f->mode));
	return 0;
}

static int cmd_dtc_clear(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	diagnostics_clear_dtcs();
	shell_print(sh, "fault memory cleared");
	return 0;
}

/* ---- ecu fault ------------------------------------------------------------- */

static int cmd_fault(const struct shell *sh, size_t argc, char **argv)
{
	if (strcmp(argv[1], "list") == 0) {
		for (int i = 0; i < FAULT_COUNT; i++) {
			shell_print(sh, "  %-11s %s%s", fault_name(i), fault_desc(i),
				    fault_active(i) ? "  [ACTIVE]" : "");
		}
		return 0;
	}
	if (strcmp(argv[1], "clear") == 0) {
		fault_clear_all();
		shell_print(sh, "all faults cleared");
		return 0;
	}

	int id = fault_find(argv[1]);
	uint32_t seconds = CONFIG_ECU_FAULT_DEFAULT_DURATION_S;

	if (id < 0) {
		shell_error(sh, "unknown fault '%s' (see 'ecu fault list')", argv[1]);
		return -EINVAL;
	}
	if (argc > 2) {
		seconds = strtoul(argv[2], NULL, 10);
		if (seconds == 0 || seconds > 600) {
			shell_error(sh, "duration must be 1..600 s");
			return -EINVAL;
		}
	}
	if (id == FAULT_TASK_HANG) {
		seconds = MIN(seconds, 3U); /* long enough to trip the watchdog */
	}
	fault_inject(id, seconds * MSEC_PER_SEC);
	shell_print(sh, "fault '%s' active for %u s", fault_name(id), seconds);
	return 0;
}

/* ---- ecu profile ----------------------------------------------------------- */

static int cmd_profile(const struct shell *sh, size_t argc, char **argv)
{
	if (argc < 2) {
		shell_print(sh, "profile: %s (idle|city|highway|sport)",
			    plant_profile_name(plant_get_profile()));
		return 0;
	}

	int prof = plant_profile_find(argv[1]);

	if (prof < 0) {
		shell_error(sh, "unknown profile '%s'", argv[1]);
		return -EINVAL;
	}
	plant_set_profile(prof);
	telemetry_post(EVT_PROFILE, (uint8_t)prof, 0, 0, 0);
	shell_print(sh, "driving profile: %s", argv[1]);
	return 0;
}

/* ---- ecu stats ------------------------------------------------------------- */

static int cmd_stats(const struct shell *sh, size_t argc, char **argv)
{
	struct health_stats h;

	if (argc > 1 && strcmp(argv[1], "reset") == 0) {
		health_reset_timing();
		shell_print(sh, "timing statistics reset");
		return 0;
	}
	health_get(&h);
	shell_print(sh, "Acquisition    : %u cycles, period %u us", h.cycles, h.period_us);
	shell_print(sh, "Release jitter : avg %u us, max %u us", h.jitter_avg_us, h.jitter_max_us);
	shell_print(sh, "Deadline misses: %u", h.deadline_misses);
	shell_print(sh, "Queue          : high-water %u/%d, overruns %u", h.queue_hwm,
		    CONFIG_ECU_SAMPLE_QUEUE_DEPTH, h.overruns);
	shell_print(sh, "Watchdog       : %u expirations, diag timeouts %u", h.wdt_expirations,
		    h.diag_timeouts);
	shell_print(sh, "Telemetry      : %u events dropped", h.event_drops);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(dtc_cmds,
	SHELL_CMD_ARG(list, NULL, "List stored DTCs ('all' to include passed ones)",
		      cmd_dtc_list, 1, 1),
	SHELL_CMD_ARG(info, NULL, "Status bits and freeze frame: info <code>", cmd_dtc_info, 2,
		      0),
	SHELL_CMD(clear, NULL, "Clear fault memory (UDS 0x14)", cmd_dtc_clear),
	SHELL_SUBCMD_SET_END);

SHELL_STATIC_SUBCMD_SET_CREATE(ecu_cmds,
	SHELL_CMD(status, NULL, "Live sensor values, mode and MIL", cmd_status),
	SHELL_CMD(dtc, &dtc_cmds, "Fault memory", NULL),
	SHELL_CMD_ARG(fault, NULL, "Inject a fault: fault <name|list|clear> [seconds]", cmd_fault,
		      2, 1),
	SHELL_CMD_ARG(profile, NULL, "Driving profile: profile [idle|city|highway|sport]",
		      cmd_profile, 1, 1),
	SHELL_CMD_ARG(stats, NULL, "Real-time statistics ('reset' to clear)", cmd_stats, 1, 1),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(ecu, &ecu_cmds, "ECU monitor commands", NULL);
