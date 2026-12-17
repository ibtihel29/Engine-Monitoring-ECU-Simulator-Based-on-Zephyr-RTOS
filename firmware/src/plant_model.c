/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file plant_model.c
 * @brief Simulated vehicle: driver, powertrain, cooling, lubrication, charging.
 *
 * The plant is only touched by the sampler task, so it needs no locking
 * (the profile is an atomic shared with the shell).
 */
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/atomic.h>

#include "ect_sensor.h"
#include "fault_inject.h"
#include "plant_model.h"

/* ---- Calibration ----------------------------------------------------------- */
#define IDLE_RPM          800.0f
#define REV_LIMIT_RPM     7000.0f
#define LIMP_RPM_LIMIT    3000.0f
#define LIMP_THROTTLE_MAX 25.0f
#define MAX_ACCEL_KMH_S   10.0f /* full throttle, no drag */
#define MAX_BRAKE_KMH_S   8.0f
#define N_GEARS           6

/* Engine rpm per km/h in each gear (index 0 = neutral). */
static const float gear_ratio[N_GEARS + 1] = {0.0f, 120.0f, 70.0f, 48.0f, 37.0f, 30.0f, 25.0f};

struct profile_cal {
	const char *name;
	float min_kmh;
	float max_kmh;
	float hold_min_s;
	float hold_max_s;
	float gain;       /* speed controller gain, %/(km/h) */
	float upshift;    /* rpm */
	float stop_ratio; /* probability (0..1) to pick a stop as next target */
};

static const struct profile_cal profiles[PROFILE_COUNT] = {
	[PROFILE_IDLE] = {"idle", 0, 0, 5, 5, 6, 2600, 1.0f},
	[PROFILE_CITY] = {"city", 25, 55, 6, 12, 6, 2400, 0.3f},
	[PROFILE_HIGHWAY] = {"highway", 95, 130, 10, 20, 5, 2600, 0.0f},
	[PROFILE_SPORT] = {"sport", 40, 175, 4, 8, 14, 5200, 0.1f},
};

struct plant {
	float speed;    /* km/h */
	float rpm;
	float throttle; /* % */
	int gear;
	float ect;  /* degC, true coolant temperature */
	float oil;  /* kPa */
	float batt; /* mV */
	float target_kmh;
	float hold_s;
};

static struct plant p;
static atomic_t profile = ATOMIC_INIT(PROFILE_CITY);

/* ---- Helpers --------------------------------------------------------------- */

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/** Uniform random number in [lo, hi]. */
static float frand(float lo, float hi)
{
	return lo + (hi - lo) * (float)(sys_rand32_get() & 0xFFFF) / 65535.0f;
}

/** First-order lag towards @p target with time constant @p tau_s. */
static float lag(float value, float target, float tau_s, float dt_s)
{
	return value + (target - value) * clampf(dt_s / tau_s, 0.0f, 1.0f);
}

static float drag_kmh_s(float v)
{
	return 0.5f + 0.00025f * v * v;
}

/* ---- Sub-models ------------------------------------------------------------ */

static void driver_step(const struct profile_cal *cal, float dt)
{
	p.hold_s -= dt;
	if (p.hold_s <= 0.0f) {
		bool stop = frand(0.0f, 1.0f) < cal->stop_ratio;

		p.target_kmh = stop ? 0.0f : frand(cal->min_kmh, cal->max_kmh);
		p.hold_s = frand(cal->hold_min_s, cal->hold_max_s);
	}
}

static void powertrain_step(const struct profile_cal *cal, float dt, enum ecu_mode mode)
{
	bool limp = (mode == ECU_MODE_LIMP_HOME);
	bool overrev = fault_active(FAULT_OVERREV);
	float err = p.target_kmh - p.speed;
	float brake = 0.0f;

	/* Driver: feed-forward (drag compensation) + proportional term. */
	if (p.target_kmh > 0.0f) {
		p.throttle = drag_kmh_s(p.speed) / MAX_ACCEL_KMH_S * 100.0f + cal->gain * err;
	} else {
		p.throttle = 0.0f;
	}
	if (err < -3.0f) {
		brake = clampf(-err * 0.8f, 0.0f, MAX_BRAKE_KMH_S);
		p.throttle = 0.0f;
	}
	if (overrev) {
		p.throttle = 100.0f; /* driver floors it while the gearbox misses a shift */
		brake = 0.0f;
	}
	if (limp) {
		p.throttle = MIN(p.throttle, LIMP_THROTTLE_MAX); /* torque limitation */
	}
	p.throttle = clampf(p.throttle, 0.0f, 100.0f);

	/* Vehicle speed. With overrev at standstill the engine free-revs in neutral. */
	bool neutral_rev = overrev && p.target_kmh == 0.0f && p.speed < 5.0f;
	float accel = neutral_rev ? 0.0f : p.throttle / 100.0f * MAX_ACCEL_KMH_S;

	accel -= (p.speed > 0.1f) ? drag_kmh_s(p.speed) + brake : 0.0f;
	p.speed = clampf(p.speed + accel * dt, 0.0f, 220.0f);

	/* Automatic gearbox. */
	float upshift = limp ? 2500.0f : cal->upshift;

	if (p.speed < 3.0f) {
		p.gear = (p.throttle > 0.0f && !neutral_rev) ? 1 : 0;
	} else if (p.gear == 0) {
		p.gear = 1;
	} else if (overrev) {
		p.gear = MIN(p.gear, 2); /* missed shift: stuck in a low gear */
	} else if (p.speed * gear_ratio[p.gear] > upshift && p.gear < N_GEARS) {
		p.gear++;
	} else if (p.gear > 1 && p.speed * gear_ratio[p.gear] < 1300.0f) {
		p.gear--;
	}

	/* Engine speed. */
	float rpm_target;

	if (neutral_rev) {
		rpm_target = IDLE_RPM + p.throttle * 62.0f; /* free revving, no load */
	} else if (p.gear == 0 || p.speed < 5.0f) {
		rpm_target = IDLE_RPM + p.throttle * 22.0f; /* clutch slipping at launch */
	} else {
		rpm_target = MAX(IDLE_RPM, p.speed * gear_ratio[p.gear]);
	}
	if (limp) {
		rpm_target = MIN(rpm_target, LIMP_RPM_LIMIT);
	}
	rpm_target = MIN(rpm_target, REV_LIMIT_RPM);
	p.rpm = lag(p.rpm, rpm_target, 0.15f, dt) + frand(-15.0f, 15.0f);
}

static void thermal_step(float dt)
{
	if (fault_active(FAULT_OVERHEAT)) {
		p.ect = lag(p.ect, 128.0f, 4.0f, dt); /* no coolant flow */
	} else {
		/* Thermostat regulates around 88-95 degC depending on load. */
		p.ect = lag(p.ect, 88.0f + 0.07f * p.throttle, 10.0f, dt);
	}
}

static void lubrication_step(float dt)
{
	float target = 60.0f + 0.065f * p.rpm - 0.4f * (p.ect - 90.0f);

	if (p.rpm < 300.0f) {
		target = 0.0f;
	}
	if (fault_active(FAULT_OIL_LEAK)) {
		target = 20.0f;
	}
	p.oil = lag(p.oil, clampf(target, 0.0f, 600.0f), 0.4f, dt);
}

static void charging_step(float dt)
{
	float target = (p.rpm > 500.0f) ? 14100.0f - 2.0f * p.throttle : 12600.0f;
	float tau = 2.0f;

	if (fault_active(FAULT_ALTERNATOR)) {
		target = 11200.0f; /* battery discharging */
		tau = 3.0f;
	} else if (fault_active(FAULT_REGULATOR)) {
		target = 16300.0f;
	}
	p.batt = lag(p.batt, target, tau, dt);
}

/* ---- Public API ------------------------------------------------------------ */

void plant_init(void)
{
	memset(&p, 0, sizeof(p));
	p.rpm = IDLE_RPM;
	p.ect = 40.0f; /* cold start */
	p.oil = 150.0f;
	p.batt = 12600.0f;
	p.hold_s = 3.0f;
}

void plant_step(float dt_s, enum ecu_mode mode)
{
	const struct profile_cal *cal = &profiles[plant_get_profile()];

	driver_step(cal, dt_s);
	powertrain_step(cal, dt_s, mode);
	thermal_step(dt_s);
	lubrication_step(dt_s);
	charging_step(dt_s);
}

void plant_read_sensors(struct ecu_sample *out)
{
	float ect_mv = ect_dc_to_mv((int16_t)(p.ect * 10.0f)) + frand(-4.0f, 4.0f);

	if (fault_active(FAULT_ECT_OPEN)) {
		ect_mv = 4985.0f + frand(-4.0f, 4.0f); /* pulled up to the 5 V rail */
	}

	out->ect_dc = 0; /* converted by the ECU diagnostics layer */
	out->ect_mv = (uint16_t)clampf(ect_mv, 0.0f, 5000.0f);
	out->rpm = (uint16_t)clampf(p.rpm, 0.0f, 9000.0f);
	out->speed_kmh = (uint16_t)(p.speed + 0.5f);
	out->oil_kpa = (uint16_t)clampf(p.oil + frand(-2.0f, 2.0f), 0.0f, 1000.0f);
	out->batt_mv = (uint16_t)clampf(p.batt + frand(-25.0f, 25.0f), 0.0f, 20000.0f);
	out->throttle_pct = (uint8_t)(p.throttle + 0.5f);
	out->gear = (uint8_t)p.gear;
}

void plant_set_profile(enum drive_profile prof)
{
	if ((unsigned int)prof < PROFILE_COUNT) {
		atomic_set(&profile, prof);
	}
}

enum drive_profile plant_get_profile(void)
{
	return (enum drive_profile)atomic_get(&profile);
}

const char *plant_profile_name(enum drive_profile prof)
{
	return ((unsigned int)prof < PROFILE_COUNT) ? profiles[prof].name : "?";
}

int plant_profile_find(const char *name)
{
	for (int i = 0; i < PROFILE_COUNT; i++) {
		if (strcmp(name, profiles[i].name) == 0) {
			return i;
		}
	}
	return -1;
}
