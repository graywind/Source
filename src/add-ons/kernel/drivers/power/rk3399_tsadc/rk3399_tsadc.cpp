/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Rockchip RK3399 TSADC (thermal sensor ADC). The firmware leaves the
 * controller completely unconfigured (AUTO_CON 0, periods at reset values,
 * no shutdown limit), so besides providing the CPU and GPU temperatures this
 * driver is the thermal safety mechanism: it brings the controller up,
 * programs the 95 C shutdown limit and samples the two channels from a
 * kernel thread. The clock gates read 0 (running); CLKGATE bits are 0 = on,
 * 1 = gated, so enabling clears them.
 *
 * Register map, clock gate bits, reset bits and the code-to-temperature table
 * follow OpenBSD's rktemp(4) 1.15 (sys/dev/fdt/rktemp.c, ISC), NetBSD's
 * rk_tsadc.c and the RK3399 CRU clock/reset bindings.
 */


#include <bus/FDT.h>

#include <AutoDeleterOS.h>

#include <thermal_sensor.h>
#include <AutoDeleterDrivers.h>
#include <KernelExport.h>
#include <device_manager.h>

#include <new>
#include <stdlib.h>
#include <string.h>


#define TSADC_DRIVER_NAME "drivers/power/rk3399_tsadc/driver_v1"


enum {
	kTsadcUserCon		= 0x0000,
	kTsadcAutoCon		= 0x0004,
	kTsadcAutoConQSel	= 1 << 1,
	kTsadcAutoConAutoEn	= 1 << 0,
	kTsadcAutoConSrcEn0	= 1 << 4,
	kTsadcAutoConSrcEn1	= 1 << 5,
	kTsadcAutoConTshutPol	= 1 << 8,
	kTsadcIntEn			= 0x0008,
	kTsadcIntEnTshutGpio0	= 1 << 4,
	kTsadcIntEnTshutGpio1	= 1 << 5,
	kTsadcIntPd			= 0x000c,
	kTsadcIntPdTshutO0	= 1 << 4,
	kTsadcIntPdTshutO1	= 1 << 5,
	kTsadcData0			= 0x0020,	// channel 0 (CPU); channel 1 at +4
	kTsadcData1			= 0x0024,
	kTsadcCompShut0		= 0x0040,
	kTsadcCompShut1		= 0x0044,
	kTsadcHightIntDebounce	= 0x0060,
	kTsadcHightTshutDebounce = 0x0064,
	kTsadcAutoPeriod	= 0x0068,
	kTsadcAutoPeriodHt	= 0x006c,
};

// RK3399 CRU: TSADC clock gates and resets (high 16 bits of a CRU write are
// the write mask).
enum {
	kCruBase			= 0xff760000,
	kCruClkGate9		= 0x0324,	// SCLK_TSADC gate, bit 10
	kCruClkGate22		= 0x0358,	// PCLK_TSADC gate, bit 13
	kCruSoftRst13		= 0x0434,	// SRST_P_TSADC, bit 5
	kCruSoftRst14		= 0x0438,	// SRST_TSADC, bit 8
	kCruGateSclkTsadc	= 1 << 10,
	kCruGatePclkTsadc	= 1 << 13,
	kCruSoftRstPTsadc	= 1 << 5,
	kCruSoftRstTsadc	= 1 << 8,
};

// Channel data are 10-bit codes; the shutdown limit is the 95 C code.
static const uint32 kShutdownCode = 633;
static const uint32 kAlertMillidegrees = 75000;
static const uint32 kCriticalMillidegrees = 95000;


// Millidegrees Celsius and ADC code (from OpenBSD rktemp's rk3399_temps).
static const struct { int32 temp; int32 code; } kRk3399Temps[] = {
	{ -40000, 402 }, { -35000, 410 }, { -30000, 419 }, { -25000, 427 },
	{ -20000, 436 }, { -15000, 444 }, { -10000, 453 }, { -5000, 461 },
	{ 0, 470 }, { 5000, 478 }, { 10000, 487 }, { 15000, 496 },
	{ 20000, 504 }, { 25000, 513 }, { 30000, 521 }, { 35000, 530 },
	{ 40000, 538 }, { 45000, 547 }, { 50000, 555 }, { 55000, 564 },
	{ 60000, 573 }, { 65000, 581 }, { 70000, 590 }, { 75000, 599 },
	{ 80000, 607 }, { 85000, 616 }, { 90000, 624 }, { 95000, 633 },
	{ 100000, 642 }, { 105000, 650 }, { 110000, 659 }, { 115000, 668 },
	{ 120000, 677 }, { 125000, 685 },
};


struct tsadc_device {
	device_node*	node;
	volatile uint8*	regs;
	AreaDeleter		regsArea;
	volatile uint8*	cru;
	AreaDeleter		cruArea;
	thread_id		thread;
	bool			quitting;
	int32			cpuTemp;
	int32			gpuTemp;
	bool			alerted;
	bool			critical;
};


static device_manager_info* sDeviceManager;

// The attached controller, for the thermal sensor module. One TSADC per SoC.
static tsadc_device* sAttachedDevice;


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


static void
cru_set(volatile uint8* cru, uint32 offset, uint32 bits)
{
	write32(cru, offset, (bits & 0xffff) | ((bits & 0xffff) << 16));
}


static void
cru_clear(volatile uint8* cru, uint32 offset, uint32 bits)
{
	write32(cru, offset, (bits & 0xffff) << 16);
}


/*!	Interpolate the ADC code to millidegrees Celsius. */
static int32
code_to_temp(uint32 code)
{
	const int32 count = sizeof(kRk3399Temps) / sizeof(kRk3399Temps[0]);
	if (code <= (uint32)kRk3399Temps[0].code)
		return kRk3399Temps[0].temp;
	if (code >= (uint32)kRk3399Temps[count - 1].code)
		return kRk3399Temps[count - 1].temp;

	int32 i = 1;
	while (i < count && (uint32)kRk3399Temps[i].code <= code)
		i++;

	const int32 code0 = kRk3399Temps[i - 1].code;
	const int32 code1 = kRk3399Temps[i].code;
	const int32 temp0 = kRk3399Temps[i - 1].temp;
	const int32 temp1 = kRk3399Temps[i].temp;
	return temp0 + (int32)((int64)(code - code0) * (temp1 - temp0)
		/ (code1 - code0));
}


/*!	Enable the TSADC clocks, release its resets and program both channels,
	including the 95 C hardware shutdown limit.
*/
static status_t
tsadc_setup(tsadc_device* device)
{
	volatile uint8* cru = device->cru;

	// CLKGATE_CON bits are 0 for a running clock and 1 for a gated one, so
	// enabling means clearing them (the firmware normally leaves both
	// running; this is then a no-op). Then release the resets.
	cru_clear(cru, kCruClkGate9, kCruGateSclkTsadc);
	cru_clear(cru, kCruClkGate22, kCruGatePclkTsadc);
	spin(10);

	cru_set(cru, kCruSoftRst13, kCruSoftRstPTsadc);
	cru_set(cru, kCruSoftRst14, kCruSoftRstTsadc);
	spin(10);
	cru_clear(cru, kCruSoftRst13, kCruSoftRstPTsadc);
	cru_clear(cru, kCruSoftRst14, kCruSoftRstTsadc);
	spin(10);

	volatile uint8* regs = device->regs;

	write32(regs, kTsadcUserCon, 13 << 6);
	write32(regs, kTsadcAutoPeriod, 1875);
	write32(regs, kTsadcAutoPeriodHt, 1875);
	write32(regs, kTsadcHightIntDebounce, 4);
	write32(regs, kTsadcHightTshutDebounce, 4);

	uint32 autoCon = kTsadcAutoConQSel | kTsadcAutoConTshutPol
		| kTsadcAutoConSrcEn0 | kTsadcAutoConSrcEn1;
	write32(regs, kTsadcAutoCon, autoCon);

	write32(regs, kTsadcCompShut0, kShutdownCode);
	write32(regs, kTsadcCompShut1, kShutdownCode);

	write32(regs, kTsadcIntPd, kTsadcIntPdTshutO0 | kTsadcIntPdTshutO1);
	write32(regs, kTsadcIntEn, kTsadcIntEnTshutGpio0
		| kTsadcIntEnTshutGpio1);

	write32(regs, kTsadcAutoCon, autoCon | kTsadcAutoConAutoEn);
	spin(20 * 1000);

	if ((read32(regs, kTsadcAutoCon) & kTsadcAutoConAutoEn) == 0)
		return B_ERROR;
	return B_OK;
}


static void
tsadc_sample(tsadc_device* device, int32& cpuTemp, int32& gpuTemp)
{
	const uint32 cpuCode = read32(device->regs, kTsadcData0) & 0x3ff;
	const uint32 gpuCode = read32(device->regs, kTsadcData1) & 0x3ff;
	cpuTemp = code_to_temp(cpuCode);
	gpuTemp = code_to_temp(gpuCode);
}


static status_t
tsadc_watchdog(void* cookie)
{
	tsadc_device* device = (tsadc_device*)cookie;

	uint32 ticks = 0;
	while (!device->quitting) {
		int32 cpu;
		int32 gpu;
		tsadc_sample(device, cpu, gpu);
		device->cpuTemp = cpu;
		device->gpuTemp = gpu;

		// Bring-up aid: a 10 s sample line for the load/thermal measurements.
		if ((ticks++ % 5) == 0)
			dprintf("tsadc: CPU %" B_PRId32 " mC, GPU %" B_PRId32 " mC\n",
				cpu, gpu);

		if (cpu >= (int32)kAlertMillidegrees
				|| gpu >= (int32)kAlertMillidegrees) {
			if (!device->alerted || cpu >= (int32)kCriticalMillidegrees
					|| gpu >= (int32)kCriticalMillidegrees) {
				dprintf("tsadc: %s: CPU %" B_PRId32 " mC, GPU %"
					B_PRId32 " mC\n",
					(cpu >= (int32)kCriticalMillidegrees
						|| gpu >= (int32)kCriticalMillidegrees)
						? "CRITICAL" : "alert",
					cpu, gpu);
				device->alerted = true;
			}
			if (cpu >= (int32)kCriticalMillidegrees
					|| gpu >= (int32)kCriticalMillidegrees)
				device->critical = true;
		} else
			device->alerted = false;

		snooze(2 * 1000 * 1000);
	}
	return B_OK;
}


static float
tsadc_supports_device(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		return 0.0f;
	}

	const char* compatible;
	if (sDeviceManager->get_attr_string(parent, "fdt/compatible",
			&compatible, false) == B_OK
			&& strcmp(compatible, "rockchip,rk3399-tsadc") == 0) {
		return 1.0f;
	}

	return 0.0f;
}


static status_t
tsadc_register_device(device_node* node)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Rockchip RK3399 TSADC" }},
		{ B_DEVICE_FLAGS, B_UINT32_TYPE,
			{ .ui32 = B_KEEP_DRIVER_LOADED }},
		{ NULL }
	};

	return sDeviceManager->register_node(node, TSADC_DRIVER_NAME, attrs,
		NULL, NULL);
}


static status_t
tsadc_init_driver(device_node* node, void** _cookie)
{
	tsadc_device* device = new(std::nothrow) tsadc_device();
	if (device == NULL)
		return B_NO_MEMORY;

	device->node = node;
	device->thread = -1;

	device_node* parent = sDeviceManager->get_parent_node(node);
	if (parent == NULL) {
		delete device;
		return B_ERROR;
	}

	fdt_device* fdt;
	fdt_device_module_info* module;
	if (sDeviceManager->get_driver(parent, (driver_module_info**)&module,
			(void**)&fdt) != B_OK) {
		sDeviceManager->put_node(parent);
		delete device;
		return B_ERROR;
	}

	uint64 regs = 0;
	uint64 regsLength = 0;
	if (!module->get_reg(fdt, 0, &regs, &regsLength)) {
		sDeviceManager->put_node(parent);
		delete device;
		return B_BAD_DATA;
	}

	device->regsArea.SetTo(map_physical_memory("Rockchip TSADC MMIO", regs,
		max_c(regsLength, (uint64)B_PAGE_SIZE), B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&device->regs));
	if (!device->regsArea.IsSet()) {
		status_t status = device->regsArea.Get();
		sDeviceManager->put_node(parent);
		delete device;
		return status;
	}

	device->cruArea.SetTo(map_physical_memory("Rockchip TSADC CRU", kCruBase,
		B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&device->cru));
	if (!device->cruArea.IsSet()) {
		status_t status = device->cruArea.Get();
		sDeviceManager->put_node(parent);
		delete device;
		return status;
	}

	sDeviceManager->put_node(parent);

	status_t status = tsadc_setup(device);
	if (status != B_OK) {
		dprintf("tsadc: enabling auto mode failed, controller left alone\n");
		delete device;
		return status;
	}

	int32 cpu;
	int32 gpu;
	tsadc_sample(device, cpu, gpu);
	device->cpuTemp = cpu;
	device->gpuTemp = gpu;
	dprintf("tsadc: attached, CPU %" B_PRId32 " mC, GPU %" B_PRId32
		" mC, shutdown limit %" B_PRIu32 " mC\n", cpu, gpu,
		kCriticalMillidegrees);

	device->thread = spawn_kernel_thread(tsadc_watchdog, "tsadc watchdog",
		B_LOW_PRIORITY, device);
	if (device->thread >= B_OK)
		resume_thread(device->thread);

	*_cookie = device;
	sAttachedDevice = device;
	return B_OK;
}


static void
tsadc_uninit_driver(void* cookie)
{
	tsadc_device* device = (tsadc_device*)cookie;
	sAttachedDevice = NULL;
	device->quitting = true;
	if (device->thread >= B_OK)
		wait_for_thread(device->thread, NULL);
	delete device;
}


static status_t
thermal_sensor_get_temperature(int32 channel, int32* milliDegrees)
{
	tsadc_device* device = sAttachedDevice;
	if (device == NULL || milliDegrees == NULL)
		return B_NO_INIT;

	int32 cpu;
	int32 gpu;
	tsadc_sample(device, cpu, gpu);
	*milliDegrees = channel == THERMAL_CHANNEL_GPU ? gpu : cpu;
	return B_OK;
}


static status_t
thermal_sensor_std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
		case B_MODULE_UNINIT:
			return B_OK;
	}
	return B_ERROR;
}


static thermal_sensor_module_info sThermalSensorModule = {
	{
		THERMAL_SENSOR_MODULE_NAME,
		0,
		thermal_sensor_std_ops
	},
	thermal_sensor_get_temperature
};


static driver_module_info sTsadcDriverModule = {
	{
		TSADC_DRIVER_NAME,
		0,
		NULL
	},

	tsadc_supports_device,
	tsadc_register_device,
	tsadc_init_driver,
	tsadc_uninit_driver,
	NULL,	// register_child_devices
	NULL,	// rescan
	NULL,	// removed
};


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};


module_info* modules[] = {
	(module_info*)&sTsadcDriverModule,
	(module_info*)&sThermalSensorModule,
	NULL
};
