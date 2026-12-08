/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Silergy SYR828 buck converter, the Pinebook Pro's vdd_gpu supply on i2c0
 * at address 0x41. The driver publishes /dev/power/gpu_voltage with a
 * microvolt get/set control.
 *
 * Register facts follow FreeBSD's syr827.c (BSD-2): the active select
 * register is VSEL0 (the DT's fcs,suspend-voltage-selector = 1 makes VSEL1
 * the suspend register), NSEL is bits 5:0 and the voltage is
 * 712500 uV + n * 12500 uV. The high bits are preserved exactly as found:
 * the enable sense documented for the syr827 is not relied on for this
 * chip (this board reads VSEL0 bit 7 set while the rail is clearly up),
 * so a set only ever changes NSEL.
 */


#include <device_manager.h>
#include <i2c.h>
#include <KernelExport.h>

#include <gpu_voltage.h>

#include <new>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define SYR828_DRIVER_NAME "drivers/power/syr828/driver_v1"
#define SYR828_DEVICE_NAME "drivers/power/syr828/device_v1"

#define SYR828_REG_VSEL0		0x00
#define SYR828_REG_VSEL1		0x01
#define SYR828_NSEL_MASK		0x3f
#define SYR828_VOLTAGE_BASE		712500
#define SYR828_VOLTAGE_STEP		12500
#define SYR828_MIN_VOLTAGE		SYR828_VOLTAGE_BASE
#define SYR828_MAX_VOLTAGE		1100000		// the GPU OPP table's top


struct syr828_device {
	device_node*		node;
	i2c_device_interface*	i2c;
	i2c_device		i2cCookie;
};


static device_manager_info* sDeviceManager;


static status_t
syr828_read(syr828_device* device, uint8 reg, uint8* value)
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
syr828_write(syr828_device* device, uint8 reg, uint8 value)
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
syr828_get_voltage(syr828_device* device, int32* microvolts)
{
	uint8 value;
	status_t status = syr828_read(device, SYR828_REG_VSEL0, &value);
	if (status != B_OK)
		return status;

	*microvolts = SYR828_VOLTAGE_BASE
		+ (value & SYR828_NSEL_MASK) * SYR828_VOLTAGE_STEP;
	return B_OK;
}


static status_t
syr828_set_voltage(syr828_device* device, int32 microvolts)
{
	if (microvolts < SYR828_MIN_VOLTAGE || microvolts > SYR828_MAX_VOLTAGE)
		return B_BAD_VALUE;

	uint8 value;
	status_t status = syr828_read(device, SYR828_REG_VSEL0, &value);
	if (status != B_OK)
		return status;

	const uint32 nsel = (microvolts - SYR828_VOLTAGE_BASE)
		/ SYR828_VOLTAGE_STEP;
	// Keep the enable state exactly as found (the bit is active low).
	value = (value & ~SYR828_NSEL_MASK) | nsel;
	status = syr828_write(device, SYR828_REG_VSEL0, value);
	if (status != B_OK)
		return status;

	int32 readback;
	status = syr828_get_voltage(device, &readback);
	if (status != B_OK)
		return status;
	if (readback != SYR828_VOLTAGE_BASE + (int32)nsel * SYR828_VOLTAGE_STEP)
		return B_ERROR;

	return B_OK;
}


static void
syr828_probe(syr828_device* device)
{
	int32 microvolts;
	status_t status = syr828_get_voltage(device, &microvolts);
	if (status != B_OK) {
		dprintf("syr828: attached, read failed: %s\n", strerror(status));
		return;
	}

	uint8 value0 = 0;
	uint8 value1 = 0;
	syr828_read(device, SYR828_REG_VSEL0, &value0);
	syr828_read(device, SYR828_REG_VSEL1, &value1);
	dprintf("syr828: attached, vdd_gpu %" B_PRId32 " uV (VSEL0 %#04x,"
		" VSEL1 %#04x)\n", microvolts, value0, value1);
}


static status_t
syr828_open(void* cookie, const char* path, int openMode, void** _cookie)
{
	*_cookie = cookie;
	return B_OK;
}


static status_t
syr828_close(void* cookie)
{
	return B_OK;
}


static status_t
syr828_free(void* cookie)
{
	return B_OK;
}


static status_t
syr828_control(void* cookie, uint32 op, void* data, size_t length)
{
	syr828_device* device = (syr828_device*)cookie;
	if (data == NULL || length != sizeof(int32))
		return B_BAD_VALUE;

	if (op == GPU_VOLTAGE_IOCTL_GET)
		return syr828_get_voltage(device, (int32*)data);
	if (op == GPU_VOLTAGE_IOCTL_SET)
		return syr828_set_voltage(device, *(int32*)data);

	return B_BAD_VALUE;
}


static status_t
syr828_init_device(void* _driverCookie, void** _cookie)
{
	*_cookie = _driverCookie;
	return B_OK;
}


static void
syr828_uninit_device(void* _cookie)
{
}


static device_module_info sSyr828DeviceModule = {
	{
		SYR828_DEVICE_NAME,
		0,
		NULL
	},
	syr828_init_device,
	syr828_uninit_device,
	NULL,
	syr828_open,
	syr828_close,
	syr828_free,
	NULL,	// read
	NULL,	// write
	NULL,	// ioctl
	syr828_control,
	NULL,	// select
	NULL	// deselect
};


static float
syr828_supports_device(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "i2c") != 0) {
		return 0.0f;
	}

	const char* name;
	if (sDeviceManager->get_attr_string(parent, ACPI_DEVICE_HID_ITEM, &name,
			false) == B_OK && strcmp(name, "silergy,syr828") == 0) {
		return 0.9f;
	}

	return 0.0f;
}


static status_t
syr828_register_device(device_node* node)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Silergy SYR828 GPU regulator" }},
		{ B_DEVICE_FLAGS, B_UINT32_TYPE,
			{ .ui32 = B_KEEP_DRIVER_LOADED }},
		{ NULL }
	};

	return sDeviceManager->register_node(node, SYR828_DRIVER_NAME, attrs,
		NULL, NULL);
}


static status_t
syr828_register_child_devices(void* cookie)
{
	syr828_device* device = (syr828_device*)cookie;
	return sDeviceManager->publish_device(device->node, "power/gpu_voltage",
		SYR828_DEVICE_NAME);
}


static status_t
syr828_init_driver(device_node* node, void** _cookie)
{
	syr828_device* device = new(std::nothrow) syr828_device();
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

	syr828_probe(device);

	*_cookie = device;
	return B_OK;
}


static void
syr828_uninit_driver(void* cookie)
{
	delete (syr828_device*)cookie;
}


static driver_module_info sSyr828DriverModule = {
	{
		SYR828_DRIVER_NAME,
		0,
		NULL
	},

	syr828_supports_device,
	syr828_register_device,
	syr828_init_driver,
	syr828_uninit_driver,
	syr828_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};


module_info* modules[] = {
	(module_info*)&sSyr828DriverModule,
	(module_info*)&sSyr828DeviceModule,
	NULL
};
