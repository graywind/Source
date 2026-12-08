/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * PowerStatus backend for RenkuOS's /dev/power/battery device (the CW2015
 * gauge on the Pinebook Pro). Used when neither ACPI nor APM reports a
 * battery.
 */
#ifndef DEVICE_DRIVER_INTERFACE_H
#define DEVICE_DRIVER_INTERFACE_H


#include "DriverInterface.h"


class DeviceDriverInterface : public PowerStatusDriverInterface {
public:
	virtual						~DeviceDriverInterface();

	virtual status_t			Connect();
	virtual void				Disconnect();

	virtual status_t			GetBatteryInfo(int32 index,
									battery_info* info);
	virtual status_t			GetExtendedBatteryInfo(int32 index,
									acpi_extended_battery_info* info);
	virtual int32				GetBatteryCount();

protected:
	virtual void				_WatchPowerStatus();

private:
	int							fDevice;
};


#endif	// DEVICE_DRIVER_INTERFACE_H
