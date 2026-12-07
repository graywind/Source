/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Rockchip RK808 PMIC, seen on the Pinebook Pro's i2c0. The only function
 * implemented here is power-off: the DEVCTRL register's DEV_OFF_RST bit
 * makes the PMIC drop the rails. The register and bit follow OpenBSD's
 * rkpmic(4) and NetBSD's rkpmic(4) (both ISC/BSD-2); FreeBSD's rk8xx powers
 * off the same way because the firmware's PSCI SYSTEM_OFF hangs on Rockchip
 * boards.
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


/*!	Power-off handler: set DEV_OFF_RST so the PMIC drops the rails. The
	write does not return if the board actually powers off; the caller falls
	back to the platform path if this returns.
*/
static status_t
rk808_power_off(void* cookie)
{
	rk808_device* device = (rk808_device*)cookie;
	uint8 value;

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
