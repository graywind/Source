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
	uint32	flags;			// BATTERY_FLAG_*
} battery_info;

// A 5 V input is present (the Pinebook's DC_DET, active low; the device tree
// notes it is also asserted by a USB-C charger).
#define BATTERY_FLAG_DC_PRESENT	0x01

#define BATTERY_IOCTL_GET_INFO	'batg'


#endif	/* _DRIVERS_BATTERY_H */
