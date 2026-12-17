/* SPDX-License-Identifier: Apache-2.0 */
/**
 * @file plant_model.h
 * @brief Simulated vehicle ("plant") seen by the ECU through its sensors.
 *
 * This module replaces the real engine and sensors. It contains a simple
 * longitudinal vehicle model (driver, gearbox, drag), first-order thermal,
 * oil and electrical models, and sensor noise. On real hardware it would be
 * replaced by ADC / CAN drivers without changing the rest of the firmware.
 */
#ifndef ECU_PLANT_MODEL_H_
#define ECU_PLANT_MODEL_H_

#include "ecu_types.h"

/** Driving profiles followed by the simulated driver. */
enum drive_profile {
	PROFILE_IDLE = 0,
	PROFILE_CITY,
	PROFILE_HIGHWAY,
	PROFILE_SPORT,
	PROFILE_COUNT
};

/** Reset the model to a cold-start state. */
void plant_init(void);

/**
 * @brief Advance the model by one time step.
 * @param dt_s Step in seconds.
 * @param mode Current ECU mode (LIMP_HOME limits torque and rpm).
 */
void plant_step(float dt_s, enum ecu_mode mode);

/** Read every sensor (raw values, with noise). ect_dc is left at 0. */
void plant_read_sensors(struct ecu_sample *out);

void plant_set_profile(enum drive_profile profile);
enum drive_profile plant_get_profile(void);
const char *plant_profile_name(enum drive_profile profile);
int plant_profile_find(const char *name);

#endif /* ECU_PLANT_MODEL_H_ */
