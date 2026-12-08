/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Backlight brightness control interface: /dev/power/backlight.
 */
#ifndef _DRIVERS_BACKLIGHT_H
#define _DRIVERS_BACKLIGHT_H


#include <SupportDefs.h>


// The value is an int32 brightness percentage (0 = off, 100 = full).
#define BACKLIGHT_IOCTL_GET_BRIGHTNESS	'blgt'
#define BACKLIGHT_IOCTL_SET_BRIGHTNESS	'blst'


#endif	/* _DRIVERS_BACKLIGHT_H */
