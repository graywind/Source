/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Rockchip RK808 PMIC, seen on the Pinebook Pro's i2c0. It provides two
 * functions: the power-off handler (DEVCTRL's DEV_OFF_RST bit makes the PMIC
 * drop the rails) and, at attach, the RTC time, which the ARM64 kernel has no
 * other source for. The register and bit facts follow OpenBSD's rkpmic(4) and
 * NetBSD's rkpmic(4) (both ISC/BSD-2); FreeBSD's rk8xx powers off the same way
 * because the firmware's PSCI SYSTEM_OFF hangs on Rockchip boards.
 *
 * The driver registers a platform power-off handler; the kernel calls it
 * after syncing and before its own power-off path, so the PMIC cuts power
 * without involving the firmware. Battery and regulator support can build on
 * the same device: the I2C access and the i2c0 bus are set up here.
 */


#include <poweroff.h>

#include <KernelExport.h>
#include <device_manager.h>
#include <i2c.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define RK808_DRIVER_NAME "drivers/power/rk808/driver_v1"

#define RK808_DEVCTRL_REG		0x4b
#define RK808_DEVCTRL_DEV_OFF_RST	(1 << 3)

// RTC: seven BCD registers (seconds, minutes, hours, day, month, year,
// weekday), a control register and a status register. Reading needs the
// GET_TIME/READSEL latch sequence; POWER_UP in the status register means the
// RTC lost power and its time is invalid.
#define RK808_RTC_TIME_REG		0x00
#define RK808_RTC_CTRL_REG		0x10
#define  RK808_RTC_CTRL_STOP_RTC	0x01
#define  RK808_RTC_CTRL_GET_TIME	0x40
#define  RK808_RTC_CTRL_READSEL		0x80
#define RK808_RTC_STATUS_REG	0x11
#define  RK808_RTC_STATUS_POWER_UP	0x80
#define RK808_RTC_TIME_BYTES	7

// The kernel has no other RTC source on arm64; the boot loader passes no
// usable time, so the clock starts in 1970 unless this driver sets it.
extern void set_real_time_clock_usecs(bigtime_t usecsSinceJan1st1970);

struct rk808_device {
	device_node*		node;
	i2c_device_interface*	i2c;
	i2c_device		i2cCookie;
};


static device_manager_info* sDeviceManager;


static status_t
rk808_read_register(rk808_device* device, uint8 reg, uint8* value)
{
	status_t status = device->i2c->acquire_bus(device->i2cCookie);
	if (status != B_OK)
		return status;
	status = device->i2c->exec_command(device->i2cCookie, I2C_OP_READ_STOP,
		&reg, 1, value, 1);
	device->i2c->release_bus(device->i2cCookie);
	return status;
}


static status_t
rk808_write_register(rk808_device* device, uint8 reg, uint8 value)
{
	uint8 command[2] = { reg, value };
	status_t status = device->i2c->acquire_bus(device->i2cCookie);
	if (status != B_OK)
		return status;
	status = device->i2c->exec_command(device->i2cCookie, I2C_OP_WRITE_STOP,
		command, sizeof(command), NULL, 0);
	device->i2c->release_bus(device->i2cCookie);
	return status;
}


static status_t
rk808_write_registers(rk808_device* device, uint8 reg, const uint8* values,
	size_t count)
{
	if (count > RK808_RTC_TIME_BYTES)
		return B_BAD_VALUE;

	status_t status = device->i2c->acquire_bus(device->i2cCookie);
	if (status != B_OK)
		return status;
	// The controller takes at most three command bytes; the register goes as
	// the command and the values as the data phase of the same write.
	status = device->i2c->exec_command(device->i2cCookie, I2C_OP_WRITE_STOP,
		&reg, 1, (void*)values, count);
	device->i2c->release_bus(device->i2cCookie);
	return status;
}


static status_t
rk808_read_registers(rk808_device* device, uint8 reg, uint8* values,
	size_t count)
{
	status_t status = device->i2c->acquire_bus(device->i2cCookie);
	if (status != B_OK)
		return status;
	status = device->i2c->exec_command(device->i2cCookie, I2C_OP_READ_STOP,
		&reg, 1, values, count);
	device->i2c->release_bus(device->i2cCookie);
	return status;
}


static uint8
rk808_bcd_to_bin(uint8 value)
{
	return (value >> 4) * 10 + (value & 0x0f);
}


static uint8
rk808_bin_to_bcd(uint8 value)
{
	return ((value / 10) << 4) | (value % 10);
}


/*!	Days since 1970-01-01 for a proleptic Gregorian date (civil calendar
	arithmetic; the standard days-from-civil identity).
*/
static int64
days_since_epoch(int year, int month, int day)
{
	year -= month <= 2;
	const int era = (year >= 0 ? year : year - 399) / 400;
	const unsigned yearOfEra = (unsigned)(year - era * 400);
	const unsigned dayOfYear
		= (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	const unsigned dayOfEra = yearOfEra * 365 + yearOfEra / 4
		- yearOfEra / 100 + dayOfYear;
	return (int64)era * 146097 + (int64)dayOfEra - 719468;
}


/*!	The inverse of days_since_epoch (the civil-from-days identity).
*/
static void
date_from_days(int64 days, int* year, int* month, int* day)
{
	days += 719468;
	const int64 era = (days >= 0 ? days : days - 146096) / 146097;
	const unsigned dayOfEra = (unsigned)(days - era * 146097);
	const unsigned yearOfEra = (dayOfEra - dayOfEra / 1460
		+ dayOfEra / 36524 - dayOfEra / 146096) / 365;
	const unsigned dayOfYear = dayOfEra
		- (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
	const unsigned monthPrime = (5 * dayOfYear + 2) / 153;
	*day = dayOfYear - (153 * monthPrime + 2) / 5 + 1;
	*month = monthPrime < 10 ? monthPrime + 3 : monthPrime - 9;
	*year = (int)(yearOfEra + era * 400 + (*month <= 2 ? 1 : 0));
}


/*!	Read the RTC once at attach and set the system clock when the time is
	valid. The ARM64 kernel has no other RTC source: the boot loader passes no
	usable time, so without this the clock starts in 1970.
*/
static void
rk808_read_rtc(rk808_device* device)
{
	uint8 ctrl;
	status_t status = rk808_read_register(device, RK808_RTC_CTRL_REG, &ctrl);
	if (status != B_OK) {
		dprintf("rk808: RTC control read failed: %s\n", strerror(status));
		return;
	}

	// Latch the time into the shadow registers for a consistent read.
	status = rk808_write_register(device, RK808_RTC_CTRL_REG,
		ctrl | RK808_RTC_CTRL_GET_TIME | RK808_RTC_CTRL_READSEL);
	if (status == B_OK) {
		spin(100);
		status = rk808_write_register(device, RK808_RTC_CTRL_REG,
			ctrl | RK808_RTC_CTRL_READSEL);
	}

	uint8 regs[RK808_RTC_TIME_BYTES];
	if (status == B_OK) {
		status = rk808_read_registers(device, RK808_RTC_TIME_REG, regs,
			sizeof(regs));
	}

	// Restore the control register (the RTC may be running or stopped).
	rk808_write_register(device, RK808_RTC_CTRL_REG, ctrl);

	if (status != B_OK) {
		dprintf("rk808: RTC read failed: %s\n", strerror(status));
		return;
	}

	uint8 rtcStatus = 0;
	rk808_read_register(device, RK808_RTC_STATUS_REG, &rtcStatus);

	int year = 2000 + rk808_bcd_to_bin(regs[5]);
	int month = rk808_bcd_to_bin(regs[4]);
	int day = rk808_bcd_to_bin(regs[3]);
	int hour = rk808_bcd_to_bin(regs[2]);
	int minute = rk808_bcd_to_bin(regs[1]);
	int second = rk808_bcd_to_bin(regs[0]);

	if ((rtcStatus & RK808_RTC_STATUS_POWER_UP) != 0 || year < 2020
		|| month < 1 || month > 12 || day < 1 || day > 31
		|| hour > 23 || minute > 59 || second > 59) {
		dprintf("rk808: RTC time invalid (%04d-%02d-%02d %02d:%02d:%02d,"
			" status %#04x), system clock left alone\n", year, month, day,
			hour, minute, second, rtcStatus);
		return;
	}

	// The RK808 accepts the 31st of November (a hardware quirk); move on to
	// December 1st like NetBSD's rkpmic does.
	if (month == 11 && day == 31) {
		day = 1;
		month = 12;
	}

	int64 days = days_since_epoch(year, month, day);
	bigtime_t seconds = ((days * 24 + hour) * 60 + minute) * 60 + second;
	set_real_time_clock_usecs(seconds * 1000000);

	dprintf("rk808: RTC %04d-%02d-%02d %02d:%02d:%02d UTC set the system"
		" clock\n", year, month, day, hour, minute, second);
}


/*!	Store the current system time in the RTC so the clock survives power-off.
	Only meaningful once the clock has been set (a 1970 time is not written);
	the two-digit BCD year limits the range to 2020-2099.
*/
static void
rk808_write_rtc(rk808_device* device)
{
	unsigned long now = real_time_clock();
	if (now < 1700000000 || now > 4102444800UL)	// 2023-11 .. 2100-01-01
		return;

	const int64 days = now / 86400;
	const uint32 secondsOfDay = (uint32)(now % 86400);
	int year, month, day;
	date_from_days(days, &year, &month, &day);
	if (year < 2020 || year > 2099)
		return;

	uint8 regs[RK808_RTC_TIME_BYTES] = {
		rk808_bin_to_bcd(secondsOfDay % 60),
		rk808_bin_to_bcd((secondsOfDay / 60) % 60),
		rk808_bin_to_bcd(secondsOfDay / 3600),
		rk808_bin_to_bcd(day),
		rk808_bin_to_bcd(month),
		rk808_bin_to_bcd(year - 2000),
		rk808_bin_to_bcd((days + 4) % 7)	// 1970-01-01 was a Thursday
	};

	uint8 ctrl;
	status_t status = rk808_read_register(device, RK808_RTC_CTRL_REG, &ctrl);
	if (status != B_OK) {
		dprintf("rk808: RTC control read failed: %s\n", strerror(status));
		return;
	}

	// Stop the counter while the registers are written, then restart it.
	status = rk808_write_register(device, RK808_RTC_CTRL_REG,
		ctrl | RK808_RTC_CTRL_STOP_RTC);
	if (status == B_OK)
		status = rk808_write_registers(device, RK808_RTC_TIME_REG, regs, sizeof(regs));
	rk808_write_register(device, RK808_RTC_CTRL_REG, ctrl);

	if (status != B_OK) {
		dprintf("rk808: RTC write failed: %s\n", strerror(status));
		return;
	}

	// A new time means the power-up flag no longer applies.
	uint8 rtcStatus;
	if (rk808_read_register(device, RK808_RTC_STATUS_REG, &rtcStatus) == B_OK
			&& (rtcStatus & RK808_RTC_STATUS_POWER_UP) != 0) {
		rk808_write_register(device, RK808_RTC_STATUS_REG,
			rtcStatus & ~RK808_RTC_STATUS_POWER_UP);
	}

	dprintf("rk808: RTC %04d-%02d-%02d %02d:%02d:%02d UTC stored\n",
		year, month, day, secondsOfDay / 3600, (secondsOfDay / 60) % 60,
		secondsOfDay % 60);
}


/*!	Power-off handler: set DEV_OFF_RST so the PMIC drops the rails. The
	write does not return if the board actually powers off; the caller falls
	back to the platform path if this returns.
*/
static status_t
rk808_power_off(void* cookie)
{
	rk808_device* device = (rk808_device*)cookie;
	uint8 value;

	// The RTC is the only clock source on this board; save the system time
	// before the rails drop.
	rk808_write_rtc(device);

	status_t status = rk808_read_register(device, RK808_DEVCTRL_REG, &value);
	if (status != B_OK) {
		dprintf("rk808: reading DEVCTRL failed: %s\n", strerror(status));
		return status;
	}

	status = rk808_write_register(device, RK808_DEVCTRL_REG,
		value | RK808_DEVCTRL_DEV_OFF_RST);
	if (status != B_OK) {
		dprintf("rk808: power-off write failed: %s\n", strerror(status));
		return status;
	}

	// The PMIC should cut power on the write; give it time to do so before
	// reporting that the board is still running.
	spin(100 * 1000);
	dprintf("rk808: power-off requested, still running\n");
	return B_ERROR;
}


//	#pragma mark - driver module


static float
rk808_supports_device(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "i2c") != 0) {
		return 0.0f;
	}

	const char* name;
	if (sDeviceManager->get_attr_string(parent, ACPI_DEVICE_HID_ITEM, &name,
			false) == B_OK && strcmp(name, "rockchip,rk808") == 0) {
		return 0.8f;
	}

	return 0.0f;
}


static status_t
rk808_register_device(device_node* node)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Rockchip RK808 PMIC" }},
		// The power-off handler must stay registered.
		{ B_DEVICE_FLAGS, B_UINT32_TYPE, { .ui32 = B_KEEP_DRIVER_LOADED }},
		{ NULL }
	};

	return sDeviceManager->register_node(node, RK808_DRIVER_NAME, attrs,
		NULL, NULL);
}


static status_t
rk808_init_driver(device_node* node, void** _cookie)
{
	rk808_device* device = (rk808_device*)calloc(1, sizeof(rk808_device));
	if (device == NULL)
		return B_NO_MEMORY;

	device->node = node;

	device_node* parent = sDeviceManager->get_parent_node(node);
	sDeviceManager->get_driver(parent, (driver_module_info**)&device->i2c,
		(void**)&device->i2cCookie);
	sDeviceManager->put_node(parent);

	if (device->i2c == NULL) {
		free(device);
		return B_ERROR;
	}

	uint8 value = 0;
	if (rk808_read_register(device, RK808_DEVCTRL_REG, &value) == B_OK) {
		dprintf("rk808: attached, DEVCTRL %#04x\n", value);
	} else {
		dprintf("rk808: attached, DEVCTRL read failed\n");
	}

	rk808_read_rtc(device);

	status_t status = register_poweroff_handler(rk808_power_off, device);
	if (status != B_OK) {
		dprintf("rk808: cannot register the power-off handler: %s\n",
			strerror(status));
		free(device);
		return status;
	}

	*_cookie = device;
	return B_OK;
}


static void
rk808_uninit_driver(void* cookie)
{
	rk808_device* device = (rk808_device*)cookie;

	unregister_poweroff_handler(rk808_power_off);
	free(device);
}


static driver_module_info sRk808DriverModule = {
	{
		RK808_DRIVER_NAME,
		0,
		NULL
	},

	rk808_supports_device,
	rk808_register_device,
	rk808_init_driver,
	rk808_uninit_driver,
	NULL,	// register_child_devices
	NULL,	// rescan
	NULL,	// removed
};


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};


module_info* modules[] = {
	(module_info*)&sRk808DriverModule,
	NULL
};
