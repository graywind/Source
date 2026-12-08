/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Battery status interface: /dev/power/battery.
 */
#ifndef _DRIVERS_BATTERY_H
#define _DRIVERS_BATTERY_H


#include <SupportDefs.h>


typedef struct battery_info {
	uint32	version;		// gauge register 0x00 (chip revision)
	uint32	millivolts;		// cell voltage
	uint32	percent;		// state of charge, 0..100
	uint32	raw;			// raw voltage ADC word
} battery_info;

#define BATTERY_IOCTL_GET_INFO	'batg'


#endif	/* _DRIVERS_BATTERY_H */
