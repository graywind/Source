/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Cellwise CW2015 battery fuel gauge, seen on the Pinebook Pro's i2c4 at
 * address 0x62. The driver binds the device, logs one reading at attach and
 * publishes /dev/power/battery with a live get-info control. It writes
 * nothing to the chip, so the gauge's running configuration and battery
 * profile are left untouched.
 *
 * Register facts and the voltage scaling (305 uV per ADC step, approximated
 * as raw * 312 / 1024 mV) follow Linux's cw2015_battery.c ([GPL] behaviour
 * facts only; no code copied).
 */


#include <device_manager.h>
#include <i2c.h>
#include <KernelExport.h>

#include <AutoDeleterOS.h>

#include <battery.h>

#include <new>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define CW2015_DRIVER_NAME "drivers/power/cw2015/driver_v1"
#define CW2015_DEVICE_NAME "drivers/power/cw2015/device_v1"

#define CW2015_REG_VERSION	0x00
#define CW2015_REG_VCELL	0x02
#define CW2015_REG_SOC		0x04

// DC_DET is GPIO4_D0 (0xff790000, pin 24, active low) per the firmware DT's
// gpio-charger node; the signal says a 5 V input (barrel jack or USB-C
// charger) is present. The input-level register moved between the two GPIO
// controller revisions (detected with the version register).
#define CW2015_GPIO_BASE	0xff790000
#define CW2015_GPIO_VER_ID	0x0078
#define CW2015_GPIO_EXT_V1	0x0050
#define CW2015_GPIO_EXT_V2	0x0070
#define CW2015_DC_DET_PIN	24


struct cw2015_device {
	device_node*		node;
	i2c_device_interface*	i2c;
	i2c_device		i2cCookie;
	volatile uint8*		gpio;		// GPIO4, for DC_DET
	AreaDeleter		gpioArea;
};


static device_manager_info* sDeviceManager;


static status_t
cw2015_read(cw2015_device* device, uint8 reg, uint8* data, size_t length)
{
	status_t status = device->i2c->acquire_bus(device->i2cCookie);
	if (status != B_OK)
		return status;
	status = device->i2c->exec_command(device->i2cCookie, I2C_OP_READ_STOP,
		&reg, 1, data, length);
	device->i2c->release_bus(device->i2cCookie);
	return status;
}


static uint32
cw2015_read32(volatile uint8* base, uint32 offset)
{
	return *(volatile uint32*)(base + offset);
}


static status_t
cw2015_read_info(cw2015_device* device, battery_info* info)
{
	uint8 version = 0;
	status_t status = cw2015_read(device, CW2015_REG_VERSION, &version, 1);
	if (status != B_OK)
		return status;

	uint8 voltageRaw[2] = { 0, 0 };
	status = cw2015_read(device, CW2015_REG_VCELL, voltageRaw,
		sizeof(voltageRaw));
	if (status != B_OK)
		return status;

	uint8 socRaw[2] = { 0, 0 };
	status = cw2015_read(device, CW2015_REG_SOC, socRaw, sizeof(socRaw));
	if (status != B_OK)
		return status;

	// The data registers are big-endian 16-bit; the state of charge is the
	// high byte (percent), the voltage is the raw ADC word.
	const uint32 cellRaw = ((uint32)voltageRaw[0] << 8) | voltageRaw[1];

	info->version = version;
	info->raw = cellRaw;
	info->millivolts = cellRaw * 312 / 1024;
	info->percent = socRaw[0];
	info->flags = 0;
	if (device->gpio != NULL) {
		const uint32 extPort = cw2015_read32(device->gpio,
			CW2015_GPIO_VER_ID) == 0
			? CW2015_GPIO_EXT_V1 : CW2015_GPIO_EXT_V2;
		if (((cw2015_read32(device->gpio, extPort) >> CW2015_DC_DET_PIN)
				& 1) == 0)
			info->flags |= BATTERY_FLAG_DC_PRESENT;
	}
	return B_OK;
}


static void
cw2015_probe(cw2015_device* device)
{
	battery_info info;
	status_t status = cw2015_read_info(device, &info);
	if (status != B_OK) {
		dprintf("cw2015: attached, read failed: %s\n", strerror(status));
		return;
	}

	dprintf("cw2015: attached, version %#04x, %" B_PRIu32 " mV, %"
		B_PRIu32 "%% (raw %#06" B_PRIx32 "), DC %s\n", info.version,
		info.millivolts, info.percent, info.raw,
		(info.flags & BATTERY_FLAG_DC_PRESENT) != 0 ? "present" : "absent");
}


static status_t
cw2015_open(void* cookie, const char* path, int openMode, void** _cookie)
{
	*_cookie = cookie;
	return B_OK;
}


static status_t
cw2015_close(void* cookie)
{
	return B_OK;
}


static status_t
cw2015_free(void* cookie)
{
	return B_OK;
}


static status_t
cw2015_control(void* cookie, uint32 op, void* data, size_t length)
{
	cw2015_device* device = (cw2015_device*)cookie;
	if (op != BATTERY_IOCTL_GET_INFO || data == NULL
			|| length != sizeof(battery_info))
		return B_BAD_VALUE;

	battery_info info;
	status_t status = cw2015_read_info(device, &info);
	if (status != B_OK)
		return status;

	memcpy(data, &info, sizeof(info));
	return B_OK;
}


static status_t
cw2015_init_device(void* _driverCookie, void** _cookie)
{
	*_cookie = _driverCookie;
	return B_OK;
}


static void
cw2015_uninit_device(void* _cookie)
{
}


static device_module_info sCw2015DeviceModule = {
	{
		CW2015_DEVICE_NAME,
		0,
		NULL
	},
	cw2015_init_device,
	cw2015_uninit_device,
	NULL,
	cw2015_open,
	cw2015_close,
	cw2015_free,
	NULL,	// read
	NULL,	// write
	NULL,	// ioctl
	cw2015_control,
	NULL,	// select
	NULL	// deselect
};


static float
cw2015_supports_device(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "i2c") != 0) {
		return 0.0f;
	}

	const char* name;
	if (sDeviceManager->get_attr_string(parent, ACPI_DEVICE_HID_ITEM, &name,
			false) == B_OK && strcmp(name, "cellwise,cw2015") == 0) {
		return 0.8f;
	}

	return 0.0f;
}


static status_t
cw2015_register_device(device_node* node)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Cellwise CW2015 battery gauge" }},
		{ B_DEVICE_FLAGS, B_UINT32_TYPE,
			{ .ui32 = B_KEEP_DRIVER_LOADED }},
		{ NULL }
	};

	return sDeviceManager->register_node(node, CW2015_DRIVER_NAME, attrs,
		NULL, NULL);
}


static status_t
cw2015_register_child_devices(void* cookie)
{
	cw2015_device* device = (cw2015_device*)cookie;
	return sDeviceManager->publish_device(device->node, "power/battery",
		CW2015_DEVICE_NAME);
}


static status_t
cw2015_init_driver(device_node* node, void** _cookie)
{
	cw2015_device* device = new(std::nothrow) cw2015_device();
	if (device == NULL)
		return B_NO_MEMORY;

	device->node = node;

	device_node* parent = sDeviceManager->get_parent_node(node);
	if (parent == NULL) {
		delete device;
		return B_ERROR;
	}
	sDeviceManager->get_driver(parent, (driver_module_info**)&device->i2c,
		(void**)&device->i2cCookie);
	sDeviceManager->put_node(parent);

	if (device->i2c == NULL) {
		delete device;
		return B_ERROR;
	}

	device->gpio = NULL;
	device->gpioArea.SetTo(map_physical_memory("GPIO4 registers",
		CW2015_GPIO_BASE, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA, (void**)&device->gpio));
	if (!device->gpioArea.IsSet()) {
		dprintf("cw2015: mapping GPIO4 failed, DC state unavailable: %s\n",
			strerror(device->gpioArea.Get()));
		device->gpio = NULL;
	}

	cw2015_probe(device);

	*_cookie = device;
	return B_OK;
}


static void
cw2015_uninit_driver(void* cookie)
{
	delete (cw2015_device*)cookie;
}


static driver_module_info sCw2015DriverModule = {
	{
		CW2015_DRIVER_NAME,
		0,
		NULL
	},

	cw2015_supports_device,
	cw2015_register_device,
	cw2015_init_driver,
	cw2015_uninit_driver,
	cw2015_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};


module_info* modules[] = {
	(module_info*)&sCw2015DriverModule,
	(module_info*)&sCw2015DeviceModule,
	NULL
};
