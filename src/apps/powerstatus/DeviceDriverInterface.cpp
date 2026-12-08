/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 */

#include "DeviceDriverInterface.h"

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

// Local copy of the private ABI in headers/private/drivers/battery.h; the
// app's DriverInterface.h defines its own battery_info type.
struct device_battery_info {
	uint32	version;
	uint32	millivolts;
	uint32	percent;
	uint32	raw;
	uint32	flags;
};

#define DEVICE_BATTERY_GET_INFO		'batg'
#define DEVICE_BATTERY_DC_PRESENT	0x01

const bigtime_t kUpdateInterval = 5000000;


DeviceDriverInterface::~DeviceDriverInterface()
{
	Disconnect();
}


status_t
DeviceDriverInterface::Connect()
{
	if (fDevice >= 0)
		return B_OK;

	fDevice = open("/dev/power/battery", O_RDONLY);
	if (fDevice < 0)
		return B_DEVICE_NOT_FOUND;

	return B_OK;
}


void
DeviceDriverInterface::Disconnect()
{
	if (fDevice >= 0) {
		close(fDevice);
		fDevice = -1;
	}
}


status_t
DeviceDriverInterface::GetBatteryInfo(int32 index, battery_info* info)
{
	if (index != 0)
		return B_BAD_VALUE;
	if (fDevice < 0)
		return B_NO_INIT;

	device_battery_info device;
	if (ioctl(fDevice, DEVICE_BATTERY_GET_INFO, &device, sizeof(device)) != 0)
		return B_ERROR;

	info->state = (device.flags & DEVICE_BATTERY_DC_PRESENT) != 0
		? BATTERY_CHARGING : BATTERY_DISCHARGING;
	info->capacity = device.percent;
	info->full_capacity = 100;
	info->time_left = -1;
	info->current_rate = -1;
	return B_OK;
}


status_t
DeviceDriverInterface::GetExtendedBatteryInfo(int32 index,
	acpi_extended_battery_info* info)
{
	return B_NOT_SUPPORTED;
}


int32
DeviceDriverInterface::GetBatteryCount()
{
	return fDevice >= 0 ? 1 : 0;
}


void
DeviceDriverInterface::_WatchPowerStatus()
{
	while (fIsWatching > 0) {
		Broadcast(kMsgUpdate);
		acquire_sem_etc(fWaitSem, 1, B_RELATIVE_TIMEOUT, kUpdateInterval);
	}
}
