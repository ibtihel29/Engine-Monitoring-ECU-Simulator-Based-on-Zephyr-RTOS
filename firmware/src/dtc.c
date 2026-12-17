/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file dtc.c
 * @brief DTC manager: debouncing, UDS status byte, maturation, aging.
 */
#include <ctype.h>
#include <string.h>

#include <zephyr/kernel.h>

#include "dtc.h"

#define FDC_MAX 127
#define FDC_MIN (-128)

/* Calibration table. Debounce counts are in monitor executions (100 ms). */
static const struct dtc_def dtc_defs[DTC_COUNT] = {
	[DTC_P0118] = {"P0118", "ECT sensor circuit high (open circuit)",
		       DTC_SEV_WARNING, 5, 10, 1000},
	[DTC_P0217] = {"P0217", "Engine coolant over-temperature",
		       DTC_SEV_CRITICAL, 5, 20, 1000},
	[DTC_P0219] = {"P0219", "Engine overspeed condition",
		       DTC_SEV_WARNING, 3, 10, 500},
	[DTC_P0524] = {"P0524", "Engine oil pressure too low",
		       DTC_SEV_CRITICAL, 5, 10, 500},
	[DTC_P0562] = {"P0562", "System voltage low",
		       DTC_SEV_WARNING, 10, 10, 2000},
	[DTC_P0563] = {"P0563", "System voltage high",
		       DTC_SEV_WARNING, 10, 10, 2000},
	[DTC_P0606] = {"P0606", "Control module processor fault (watchdog)",
		       DTC_SEV_CRITICAL, 1, 50, 0},
};

static struct dtc_record records[DTC_COUNT];
static K_MUTEX_DEFINE(dtc_lock);

static void reset_all_locked(void)
{
	memset(records, 0, sizeof(records));
	for (int i = 0; i < DTC_COUNT; i++) {
		records[i].status = DTC_ST_TNCSLC | DTC_ST_TNCTOC;
		records[i].fdc = 0;
	}
}

void dtc_init(void)
{
	k_mutex_lock(&dtc_lock, K_FOREVER);
	reset_all_locked();
	k_mutex_unlock(&dtc_lock);
}

void dtc_clear_all(void)
{
	/* UDS 0x14: every status bit is reset except the "not completed" ones. */
	dtc_init();
}

static uint32_t report_failed(const struct dtc_def *def, struct dtc_record *rec,
			      uint32_t now_ms, const struct dtc_freeze_frame *ff)
{
	uint32_t events = 0;
	/* Jump-to-zero on direction change, then step towards FDC_MAX. */
	int fdc = MAX(rec->fdc, 0) + DIV_ROUND_UP(FDC_MAX, def->fail_samples);

	rec->fdc = (int8_t)MIN(fdc, FDC_MAX);

	if (rec->fdc == FDC_MAX && !(rec->status & DTC_ST_TF)) {
		rec->status |= DTC_ST_TF | DTC_ST_TFTOC | DTC_ST_PDTC | DTC_ST_TFSLC;
		if (rec->occurrences < UINT16_MAX) {
			rec->occurrences++;
		}
		rec->fail_since_ms = now_ms;
		if (!rec->freeze_valid) {
			rec->first_fail_ms = now_ms;
			if (ff != NULL) {
				rec->freeze = *ff;
				rec->freeze_valid = true;
			}
		}
		events |= DTC_EVT_FAILED;
	}

	if (rec->status & DTC_ST_TF) {
		rec->last_fail_ms = now_ms;

		/* Maturation: pending -> confirmed after a persistent failure. */
		if (!(rec->status & DTC_ST_CDTC) &&
		    (now_ms - rec->fail_since_ms) >= def->confirm_ms) {
			rec->status |= DTC_ST_CDTC;
			events |= DTC_EVT_CONFIRMED;
		}
		if (rec->status & DTC_ST_CDTC) {
			rec->status |= DTC_ST_WIR;
		}
	}

	return events;
}

static uint32_t report_passed(const struct dtc_def *def, struct dtc_record *rec,
			      uint32_t now_ms)
{
	uint32_t events = 0;
	int fdc = MIN(rec->fdc, 0) - DIV_ROUND_UP(-FDC_MIN, def->pass_samples);

	rec->fdc = (int8_t)MAX(fdc, FDC_MIN);

	if (rec->fdc == FDC_MIN && (rec->status & DTC_ST_TF)) {
		rec->status &= ~(DTC_ST_TF | DTC_ST_PDTC | DTC_ST_WIR);
		rec->healed_ms = now_ms;
		events |= DTC_EVT_PASSED;
	}

	/* Aging: a healed confirmed DTC is forgotten after a fault-free period. */
	if ((rec->status & DTC_ST_CDTC) && !(rec->status & DTC_ST_TF) &&
	    (now_ms - rec->healed_ms) >= CONFIG_ECU_DTC_AGING_MS) {
		rec->status &= ~DTC_ST_CDTC;
		events |= DTC_EVT_AGED;
	}

	return events;
}

uint32_t dtc_report(enum dtc_id id, bool failed, uint32_t now_ms,
		    const struct dtc_freeze_frame *ff)
{
	uint32_t events;

	if ((unsigned int)id >= DTC_COUNT) {
		return 0;
	}

	k_mutex_lock(&dtc_lock, K_FOREVER);
	records[id].status &= ~(DTC_ST_TNCSLC | DTC_ST_TNCTOC);
	events = failed ? report_failed(&dtc_defs[id], &records[id], now_ms, ff)
			: report_passed(&dtc_defs[id], &records[id], now_ms);
	k_mutex_unlock(&dtc_lock);

	return events;
}

const struct dtc_def *dtc_def_get(enum dtc_id id)
{
	return ((unsigned int)id < DTC_COUNT) ? &dtc_defs[id] : NULL;
}

int dtc_find(const char *code)
{
	for (int i = 0; i < DTC_COUNT; i++) {
		const char *a = dtc_defs[i].code;
		const char *b = code;

		while (*a != '\0' && toupper((unsigned char)*b) == *a) {
			a++;
			b++;
		}
		if (*a == '\0' && *b == '\0') {
			return i;
		}
	}
	return -1;
}

bool dtc_get(enum dtc_id id, struct dtc_record *out)
{
	if ((unsigned int)id >= DTC_COUNT || out == NULL) {
		return false;
	}
	k_mutex_lock(&dtc_lock, K_FOREVER);
	*out = records[id];
	k_mutex_unlock(&dtc_lock);
	return true;
}

void dtc_snapshot(struct dtc_record out[DTC_COUNT])
{
	k_mutex_lock(&dtc_lock, K_FOREVER);
	memcpy(out, records, sizeof(records));
	k_mutex_unlock(&dtc_lock);
}

bool dtc_mil_requested(void)
{
	bool mil = false;

	k_mutex_lock(&dtc_lock, K_FOREVER);
	for (int i = 0; i < DTC_COUNT; i++) {
		mil |= (records[i].status & DTC_ST_WIR) != 0;
	}
	k_mutex_unlock(&dtc_lock);
	return mil;
}

enum ecu_mode dtc_required_mode(void)
{
	enum ecu_mode mode = ECU_MODE_NORMAL;

	k_mutex_lock(&dtc_lock, K_FOREVER);
	for (int i = 0; i < DTC_COUNT; i++) {
		if (!(records[i].status & DTC_ST_TF)) {
			continue;
		}
		if (dtc_defs[i].severity == DTC_SEV_CRITICAL) {
			mode = ECU_MODE_LIMP_HOME;
			break;
		}
		mode = ECU_MODE_DEGRADED;
	}
	k_mutex_unlock(&dtc_lock);
	return mode;
}
