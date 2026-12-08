/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Cellwise CW2015 battery fuel gauge, seen on the Pinebook Pro's i2c4 at
 * address 0x62. Read-only probe: it reads the chip version, the cell voltage
 * and the state of charge once at attach and logs them; it writes nothing, so
 * the gauge's running configuration and battery profile are left untouched.
 *
 * Register facts and the voltage scaling (305 uV per ADC step, approximated
 * as raw * 312 / 1024 mV) follow Linux's cw2015_battery.c ([GPL] behaviour
 * facts only; no code copied).
 */


#include <device_manager.h>
#include <i2c.h>
#include <KernelExport.h>

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define CW2015_DRIVER_NAME "drivers/power/cw2015/driver_v1"

#define CW2015_REG_VERSION	0x00
#define CW2015_REG_VCELL	0x02
#define CW2015_REG_SOC		0x04


struct cw2015_device {
	device_node*		node;
	i2c_device_interface*	i2c;
	i2c_device		i2cCookie;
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


static void
cw2015_probe(cw2015_device* device)
{
	uint8 version = 0;
	status_t status = cw2015_read(device, CW2015_REG_VERSION, &version, 1);
	if (status != B_OK) {
		dprintf("cw2015: attached, version read failed: %s\n",
			strerror(status));
		return;
	}

	uint8 voltageRaw[2] = { 0, 0 };
	status = cw2015_read(device, CW2015_REG_VCELL, voltageRaw,
		sizeof(voltageRaw));

	uint8 socRaw[2] = { 0, 0 };
	status_t socStatus = cw2015_read(device, CW2015_REG_SOC, socRaw,
		sizeof(socRaw));

	if (status != B_OK || socStatus != B_OK) {
		dprintf("cw2015: attached, version %#04x, data read failed: %s\n",
			version, strerror(status != B_OK ? status : socStatus));
		return;
	}

	// The data registers are big-endian 16-bit; the state of charge is the
	// high byte (percent), the voltage is the raw ADC word.
	const uint32 cellRaw = ((uint32)voltageRaw[0] << 8) | voltageRaw[1];
	const uint32 millivolts = cellRaw * 312 / 1024;
	const uint32 soc = socRaw[0];

	dprintf("cw2015: attached, version %#04x, %" B_PRIu32 " mV, %"
		B_PRIu32 "%% (raw %#06" B_PRIx32 ")\n", version, millivolts, soc,
		cellRaw);
}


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
		{ NULL }
	};

	return sDeviceManager->register_node(node, CW2015_DRIVER_NAME, attrs,
		NULL, NULL);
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
	NULL,	// register_child_devices
	NULL,	// rescan
	NULL,	// removed
};


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};


module_info* modules[] = {
	(module_info*)&sCw2015DriverModule,
	NULL
};
