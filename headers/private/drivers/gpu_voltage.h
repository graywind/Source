/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * GPU supply voltage interface: /dev/power/gpu_voltage. The value is an
 * int32 in microvolts.
 */
#ifndef _DRIVERS_GPU_VOLTAGE_H
#define _DRIVERS_GPU_VOLTAGE_H


#include <SupportDefs.h>


#define GPU_VOLTAGE_IOCTL_GET	'gvgt'
#define GPU_VOLTAGE_IOCTL_SET	'gvst'


#endif	/* _DRIVERS_GPU_VOLTAGE_H */
