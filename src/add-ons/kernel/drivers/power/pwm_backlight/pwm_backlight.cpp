/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * PWM backlight for the Pinebook Pro's eDP panel ("pwm-backlight" node on
 * PWM0). The driver binds to the device tree node, maps PWM0 and the PMU
 * clock unit, makes sure the PWM clock gate is open and publishes
 * /dev/power/backlight with a percentage get/set control. It does not touch
 * the PWM at attach: the firmware leaves the panel lit, so the current
 * period and duty are read and preserved until userland changes them.
 *
 * PWM register facts (Linux pwm-rockchip's pwm_data_v2, used for the
 * rk3288/rk3399 compatible): period at 0x04, duty at 0x08, control at 0x0c,
 * prescaler 1, enable = ENABLE | CONTINUOUS; CTRL bits ENABLE (1<<0),
 * CONTINUOUS (1<<1), DUTY_POSITIVE (1<<3). The PMUCRU gate for
 * PCLK_RKPWM_PMU is 0xff750304 bit 10 and reads 0 when running ([GPL]
 * behaviour facts only; no code copied).
 */


#include <bus/FDT.h>

#include <AutoDeleterDrivers.h>
#include <AutoDeleterOS.h>
#include <KernelExport.h>
#include <device_manager.h>

#include <backlight.h>

#include <new>
#include <string.h>


#define PWM_BACKLIGHT_DRIVER_NAME "drivers/power/pwm_backlight/driver_v1"
#define PWM_BACKLIGHT_DEVICE_NAME "drivers/power/pwm_backlight/device_v1"


enum {
	kPwmBase			= 0xff420000,	// PWM0 (the backlight's controller)
	kPwmCntr			= 0x0000,
	kPwmPeriod			= 0x0004,
	kPwmDuty			= 0x0008,
	kPwmCtrl			= 0x000c,
	kPwmCtrlEnable		= 1 << 0,
	kPwmCtrlContinuous	= 1 << 1,
	kPwmEnableConf		= kPwmCtrlEnable | kPwmCtrlContinuous,

	kPmuCruBase			= 0xff750000,
	kPmuCruGate1		= 0x0104,	// PMUCRU CLKGATE_CON(1) (PMUCRU uses 0x100 base)
	kPmuCruPclkRkPwm	= 1 << 10,	// PCLK_RKPWM_PMU gate, 0 = running
};


struct backlight_device {
	device_node*	node;
	volatile uint8*	pwm;
	AreaDeleter		pwmArea;
	volatile uint8*	pmucru;
	AreaDeleter		pmucruArea;
	uint32			periodTicks;
	int32			brightness;
};


static device_manager_info* sDeviceManager;


static uint32
read32(volatile uint8* base, uint32 offset)
{
	return *(volatile uint32*)(base + offset);
}


static void
write32(volatile uint8* base, uint32 offset, uint32 value)
{
	*(volatile uint32*)(base + offset) = value;
}


static status_t
backlight_set_brightness(backlight_device* device, int32 percent)
{
	if (percent < 0)
		percent = 0;
	if (percent > 100)
		percent = 100;

	const uint32 duty = (uint32)((uint64)device->periodTicks * percent / 100);

	uint32 ctrl = read32(device->pwm, kPwmCtrl);
	write32(device->pwm, kPwmDuty, duty);
	write32(device->pwm, kPwmCtrl, ctrl | kPwmEnableConf);

	const uint32 dutyRead = read32(device->pwm, kPwmDuty);
	const uint32 ctrlRead = read32(device->pwm, kPwmCtrl);
	if (dutyRead != duty || (ctrlRead & kPwmEnableConf) != kPwmEnableConf) {
		dprintf("backlight: setting %" B_PRId32 "%% failed (duty %"
			B_PRIu32 " ctrl %#08" B_PRIx32 ")\n", percent, dutyRead,
			ctrlRead);
		return B_ERROR;
	}

	device->brightness = percent;
	return B_OK;
}


static status_t
backlight_open(void* cookie, const char* path, int openMode, void** _cookie)
{
	*_cookie = cookie;
	return B_OK;
}


static status_t
backlight_close(void* cookie)
{
	return B_OK;
}


static status_t
backlight_free(void* cookie)
{
	return B_OK;
}


static status_t
backlight_control(void* cookie, uint32 op, void* data, size_t length)
{
	backlight_device* device = (backlight_device*)cookie;
	if (data == NULL || length != sizeof(int32))
		return B_BAD_VALUE;

	if (op == BACKLIGHT_IOCTL_GET_BRIGHTNESS) {
		*(int32*)data = device->brightness;
		return B_OK;
	}
	if (op == BACKLIGHT_IOCTL_SET_BRIGHTNESS)
		return backlight_set_brightness(device, *(int32*)data);

	return B_BAD_VALUE;
}


static status_t
backlight_init_device(void* _driverCookie, void** _cookie)
{
	*_cookie = _driverCookie;
	return B_OK;
}


static void
backlight_uninit_device(void* _cookie)
{
}


static device_module_info sBacklightDeviceModule = {
	{
		PWM_BACKLIGHT_DEVICE_NAME,
		0,
		NULL
	},
	backlight_init_device,
	backlight_uninit_device,
	NULL,
	backlight_open,
	backlight_close,
	backlight_free,
	NULL,	// read
	NULL,	// write
	NULL,	// ioctl
	backlight_control,
	NULL,	// select
	NULL	// deselect
};


static float
pwm_backlight_supports_device(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		return 0.0f;
	}

	const char* compatible;
	if (sDeviceManager->get_attr_string(parent, "fdt/compatible",
			&compatible, false) == B_OK
			&& strcmp(compatible, "pwm-backlight") == 0) {
		return 1.0f;
	}

	return 0.0f;
}


static status_t
pwm_backlight_register_device(device_node* node)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "PWM backlight" }},
		{ B_DEVICE_FLAGS, B_UINT32_TYPE,
			{ .ui32 = B_KEEP_DRIVER_LOADED }},
		{ NULL }
	};

	return sDeviceManager->register_node(node, PWM_BACKLIGHT_DRIVER_NAME,
		attrs, NULL, NULL);
}


static status_t
pwm_backlight_register_child_devices(void* cookie)
{
	backlight_device* device = (backlight_device*)cookie;
	return sDeviceManager->publish_device(device->node, "power/backlight",
		PWM_BACKLIGHT_DEVICE_NAME);
}


static status_t
pwm_backlight_init_driver(device_node* node, void** _cookie)
{
	backlight_device* device = new(std::nothrow) backlight_device();
	if (device == NULL)
		return B_NO_MEMORY;

	device->node = node;

	device->pwmArea.SetTo(map_physical_memory("PWM0 registers", kPwmBase,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&device->pwm));
	if (!device->pwmArea.IsSet()) {
		status_t status = device->pwmArea.Get();
		delete device;
		return status;
	}

	device->pmucruArea.SetTo(map_physical_memory("PMUCRU registers",
		kPmuCruBase, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&device->pmucru));
	if (!device->pmucruArea.IsSet()) {
		status_t status = device->pmucruArea.Get();
		delete device;
		return status;
	}

	// The gate is 0 for a running clock; clearing it is a no-op when the
	// firmware already runs the PWM (the panel is lit before we attach).
	const uint32 gate = read32(device->pmucru, kPmuCruGate1);
	if ((gate & kPmuCruPclkRkPwm) != 0) {
		write32(device->pmucru, kPmuCruGate1,
			(kPmuCruPclkRkPwm << 16) | 0);
		spin(10);
	}

	device->periodTicks = read32(device->pwm, kPwmPeriod);
	const uint32 duty = read32(device->pwm, kPwmDuty);
	const uint32 ctrl = read32(device->pwm, kPwmCtrl);

	device->brightness = device->periodTicks != 0
		? (int32)((uint64)duty * 100 / device->periodTicks) : 0;

	dprintf("backlight: PWM0 period %" B_PRIu32 " duty %" B_PRIu32
		" ctrl %#08" B_PRIx32 " (brightness %" B_PRId32 "%%, gate %#08"
		B_PRIx32 ")\n", device->periodTicks, duty, ctrl, device->brightness,
		gate);

	*_cookie = device;
	return B_OK;
}


static void
pwm_backlight_uninit_driver(void* cookie)
{
	delete (backlight_device*)cookie;
}


static driver_module_info sPwmBacklightDriverModule = {
	{
		PWM_BACKLIGHT_DRIVER_NAME,
		0,
		NULL
	},

	pwm_backlight_supports_device,
	pwm_backlight_register_device,
	pwm_backlight_init_driver,
	pwm_backlight_uninit_driver,
	pwm_backlight_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
};


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};


module_info* modules[] = {
	(module_info*)&sPwmBacklightDriverModule,
	(module_info*)&sBacklightDeviceModule,
	NULL
};
