/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Kernel-private thermal sensor interface: a driver that owns an SoC
 * temperature controller exports this module so other drivers can read a
 * zone without touching the controller's registers.
 */
#ifndef _DRIVERS_THERMAL_SENSOR_H
#define _DRIVERS_THERMAL_SENSOR_H


#include <module.h>


#define THERMAL_SENSOR_MODULE_NAME	"drivers/power/rk3399_tsadc/sensor_v1"

#define THERMAL_CHANNEL_CPU	0
#define THERMAL_CHANNEL_GPU	1


typedef struct thermal_sensor_module_info {
	module_info	info;
	status_t	(*get_temperature)(int32 channel, int32* milliDegrees);
} thermal_sensor_module_info;


#endif	/* _DRIVERS_THERMAL_SENSOR_H */
