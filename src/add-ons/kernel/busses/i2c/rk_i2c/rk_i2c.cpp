/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Ported-from: OpenBSD sys/dev/fdt/rkiic.c 1.8
 * Ported-from-license: ISC
 * Ported-from: NetBSD sys/arch/arm/rockchip/rk_i2c.c 1.14 (slave NAK)
 * Ported-from-license: BSD-2-Clause
 *
 * Rockchip I2C controller ("rockchip,rk3399-i2c"), as on the Pinebook Pro
 * (i2c0 with the RK808 PMIC). The children of the device tree node are
 * registered as I2C devices, with their first "compatible" string as the
 * hardware ID.
 *
 * The register map and the transfer sequence follow OpenBSD's rkiic(4); the
 * controller is polled, no interrupt is used. The SCL divider is computed
 * from the "assigned-clock-rates" property (200 MHz for i2c0 in the RK3399
 * device tree) and "clock-frequency". The i2c and pclk gates are left on by
 * U-Boot; there is no Rockchip clock driver yet (shortcut: add clock and
 * reset handling when one exists).
 */


#include "rk_i2c.h"

#include <bus/FDT.h>

#include <AutoDeleterDrivers.h>
#include <ByteOrder.h>
#include <KernelExport.h>

#include <new>
#include <string.h>


#define ERROR(x...)	dprintf(x)


// Registers (OpenBSD rkiic.c).
enum {
	kRkI2cCon			= 0x0000,
	kRkI2cConAct2Nak	= 1 << 6,
	kRkI2cConNak		= 1 << 5,
	kRkI2cConStop		= 1 << 4,
	kRkI2cConStart		= 1 << 3,
	kRkI2cConModeMask	= 3 << 1,
	kRkI2cConModeTx		= 0 << 1,
	kRkI2cConModeRrx	= 1 << 1,
	kRkI2cConModeRx		= 2 << 1,
	kRkI2cConEnable		= 1 << 0,

	kRkI2cClkDiv		= 0x0004,
	kRkI2cMRxAddr		= 0x0008,
	kRkI2cMRxAddrAddLvld	= 1 << 24,
	kRkI2cMRxRAddr		= 0x000c,
	kRkI2cMRxRAddrSrAddLvld	= 1 << 24,
	kRkI2cMTxCnt		= 0x0010,
	kRkI2cMRxCnt		= 0x0014,
	kRkI2cIpd			= 0x001c,
	kRkI2cIpdNakrcv		= 1 << 6,
	kRkI2cIpdStop		= 1 << 5,
	kRkI2cIpdStart		= 1 << 4,
	kRkI2cIpdMbrf		= 1 << 3,
	kRkI2cIpdMbtf		= 1 << 2,
	kRkI2cIpdAll		= 0xff,
	kRkI2cTxData0		= 0x0100,
	kRkI2cRxData0		= 0x0200
};

static const uint32 kPollTimeout = 1000;
static const uint32 kPollDelay = 10;
	// up to 10 ms per phase, as in the reference

static const char* const kCompatible[] = {
	"rockchip,rk3399-i2c",
	"rockchip,rk3288-i2c",
	"rockchip,rk3328-i2c",
	NULL
};


static fdt_device_module_info*
get_fdt(device_node* node, fdt_device** _dev)
{
	fdt_device_module_info* module;
	if (gDeviceManager->get_driver(node, (driver_module_info**)&module,
			(void**)_dev) != B_OK) {
		return NULL;
	}
	return module;
}


static uint32
get_prop_u32(fdt_device_module_info* module, fdt_device* dev,
	const char* name, uint32 defaultValue)
{
	int length;
	const uint32* prop = (const uint32*)module->get_prop(dev, name, &length);
	if (prop == NULL || length < 4)
		return defaultValue;
	return B_BENDIAN_TO_HOST_INT32(*prop);
}


float
RkI2c::SupportsDevice(device_node* parent)
{
	const char* bus;
	if (gDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		return 0.0f;
	}

	const char* compatible;
	if (gDeviceManager->get_attr_string(parent, "fdt/compatible",
			&compatible, false) != B_OK) {
		return 0.0f;
	}

	for (int32 i = 0; kCompatible[i] != NULL; i++) {
		if (strcmp(compatible, kCompatible[i]) == 0)
			return 1.0f;
	}

	return 0.0f;
}


status_t
RkI2c::RegisterDevice(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Rockchip I2C Controller" }},
		{ B_DEVICE_FIXED_CHILD, B_STRING_TYPE,
			{ .string = I2C_FOR_CONTROLLER_MODULE_NAME }},
		{ NULL }
	};

	return gDeviceManager->register_node(parent, RK_I2C_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


status_t
RkI2c::InitDriver(device_node* node, RkI2c*& outDriver)
{
	RkI2c* driver = new(std::nothrow) RkI2c();
	if (driver == NULL)
		return B_NO_MEMORY;

	status_t status = driver->InitDriverInt(node);
	if (status != B_OK) {
		delete driver;
		return status;
	}

	outDriver = driver;
	return B_OK;
}


status_t
RkI2c::InitDriverInt(device_node* node)
{
	device_node* parent = gDeviceManager->get_parent_node(node);
	if (parent == NULL)
		return B_ERROR;

	const char* bus;
	if (gDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		gDeviceManager->put_node(parent);
		return B_ERROR;
	}

	fdt_device* dev;
	fdt_device_module_info* module = get_fdt(parent, &dev);
	if (module == NULL) {
		gDeviceManager->put_node(parent);
		return B_ERROR;
	}

	uint64 regs = 0;
	uint64 regsLength = 0;
	if (!module->get_reg(dev, 0, &regs, &regsLength)) {
		gDeviceManager->put_node(parent);
		return B_BAD_DATA;
	}

	fRegsArea.SetTo(map_physical_memory("Rockchip i2c MMIO", regs,
		max_c(regsLength, (uint64)B_PAGE_SIZE), B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&fRegs));
	if (!fRegsArea.IsSet()) {
		gDeviceManager->put_node(parent);
		return fRegsArea.Get();
	}

	fBase = regs;
	// The reference is kept for the child scan, put in UninitDriver().
	fFdtNode = parent;

	uint32 busSpeed = get_prop_u32(module, dev, "clock-frequency", 100000);
	uint32 clockRate = get_prop_u32(module, dev, "assigned-clock-rates", 0);
	if (clockRate == 0)
		clockRate = 200000000;
		// shortcut: the RK3399 device tree assigns 200 MHz to SCLK_I2C0;
		// replace with the real rate once a Rockchip clock driver exists.

	// The Pinebook Pro's U-Boot does not configure i2c4 (the battery gauge's
	// bus at 0xff3d0000): its PMU clock gates, divider, reset and the GPIO1
	// pins are left unset, so every transfer times out. Bring it up here
	// with the RK3399 PMUCRU/PMUGRF register facts. The PMUCRU uses its own
	// offsets (CLKSEL 0x80, CLKGATE 0x100, SOFTRST 0x110), not the CRU's.
	if (regs == 0xff3d0000) {
		void* pmucru = NULL;
		void* pmugrf = NULL;
		void* cru = NULL;
		area_id pmucruArea = map_physical_memory("rk_i2c PMUCRU",
			0xff750000ull, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &pmucru);
		area_id pmugrfArea = map_physical_memory("rk_i2c PMUGRF",
			0xff320000ull, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &pmugrf);
		area_id cruArea = map_physical_memory("rk_i2c CRU",
			0xff760000ull, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &cru);
		if (pmucruArea >= B_OK && pmugrfArea >= B_OK && cruArea >= B_OK) {
			volatile uint32* pmu = (volatile uint32*)pmucru;
			volatile uint32* grf = (volatile uint32*)pmugrf;
			volatile uint32* cruRegs = (volatile uint32*)cru;

			// Open the SCLK (CLKGATE_CON(0) bit 10) and PCLK
			// (CLKGATE_CON(1) bit 8) gates; 0 = running. These are
			// PMUCRU clocks.
			pmu[0x100 / 4] = (1u << 10) << 16;
			pmu[0x104 / 4] = (1u << 8) << 16;

			// Deassert SRST_I2C4 (reset ID 237): the reset lives in the
			// main CRU (SOFTRST_CON(14)), not in the PMUCRU.
			cruRegs[0x438 / 4] = ((1u << 13) << 16) | (1u << 13);
			spin(10);
			cruRegs[0x438 / 4] = (1u << 13) << 16;

			// SCLK_I2C4_PMU: the RK3399 rounds the requested 200 MHz up
			// to PPLL (676 MHz) divided by 4 = 169 MHz; CLKSEL_CON(3)
			// bits 6:0 hold divider - 1, so the field is 3. The value is
			// the one observed on the working Debian install (hw-behavior
			// targets/pinebook-pro/battery-charger.md).
			pmu[0x08c / 4] = (0x7fu << 16) | 3u;
			clockRate = 676000000 / 4;

			// Pin mux: i2c4 SCL/SDA are GPIO1 11/12, function 1. The
			// RK3399 PMUGRF uses one 32-bit register per eight pins with
			// two bits per pin, so bank 1 group B (pins 8-15) is the
			// single register at 0xff320014; pin 11 sits in bits 6:7 and
			// pin 12 in bits 8:9. The observed working value was
			// 0x816a (pins 11 and 12 both function 1); the high 16 bits
			// are the write mask.
			grf[0x014 / 4] = (0x3c0u << 16) | 0x140u;

			dprintf("rk_i2c: i2c4 bus brought up (PMUCRU gates, CRU reset,"
				" PPLL/3, GPIO1 11/12 mux)\n");
		} else {
			ERROR("i2c4: PMUCRU/PMUGRF mapping failed\n");
		}
		if (pmucruArea >= B_OK)
			delete_area(pmucruArea);
		if (pmugrfArea >= B_OK)
			delete_area(pmugrfArea);
		if (cruArea >= B_OK)
			delete_area(cruArea);
	}

	uint32 div = 2;
	while (clockRate > div * busSpeed * 8)
		div++;
	uint32 divLow = div / 2;
	uint32 divHigh = div - divLow;
	Write32(kRkI2cClkDiv, ((divHigh - 1) & 0xffff) << 16
		| ((divLow - 1) & 0xffff));

	dprintf("rk_i2c: bus at %#" B_PRIx64 ", %" B_PRIu32 " Hz, clock %"
		B_PRIu32 " Hz, divider %" B_PRIu32 "/%" B_PRIu32 "\n", regs,
		busSpeed, clockRate, divHigh, divLow);

	return B_OK;
}


void
RkI2c::UninitDriver()
{
	if (fFdtNode != NULL)
		gDeviceManager->put_node(fFdtNode);
	delete this;
}


//	#pragma mark - I2C controller


void
RkI2c::SetI2cBus(i2c_bus bus)
{
	fBus = bus;
}


status_t
RkI2c::ScanBus()
{
	fdt_device* dev;
	fdt_device_module_info* module = get_fdt(fFdtNode, &dev);
	if (module == NULL) {
		ERROR("no device tree access, the bus is not scanned\n");
		return B_ERROR;
	}

	device_attr attrs[] = {
		{ B_DEVICE_BUS, B_STRING_TYPE, { .string = "fdt" }},
		{ NULL }
	};

	bool sawGauge = false;
	device_node* child = NULL;
	while (gDeviceManager->get_next_child_node(fFdtNode, attrs, &child)
			== B_OK) {
		const char* name = NULL;
		if (gDeviceManager->get_attr_string(child, "fdt/name", &name, false)
				!= B_OK) {
			name = "?";
		}

		int length;
		const char* status = (const char*)module->get_node_prop(child,
			"status", &length);
		if (status != NULL && strcmp(status, "okay") != 0
			&& strcmp(status, "ok") != 0) {
			dprintf("rk_i2c: %s: disabled, skipped\n", name);
			continue;
		}

		const char* compatible;
		if (gDeviceManager->get_attr_string(child, "fdt/compatible",
				&compatible, false) != B_OK) {
			ERROR("%s: no compatible string, skipped\n", name);
			continue;
		}

		const uint32* reg = (const uint32*)module->get_node_prop(child, "reg",
			&length);
		uint32 address = reg != NULL && length >= 4
			? B_BENDIAN_TO_HOST_INT32(*reg) : UINT32_MAX;
		if (address > 0x3ff) {
			ERROR("%s: no valid I2C address, skipped\n", name);
			continue;
		}

		if (address == 0x62)
			sawGauge = true;

		char* cidList[1] = { NULL };
		status_t result = gI2c->register_device(fBus, (i2c_addr)address,
			(char*)compatible, cidList, NULL);
		if (result != B_OK) {
			ERROR("device %s at %#" B_PRIx32 ": %s\n", compatible, address,
				strerror(result));
		}
	}

	// The Pinebook Pro's U-Boot device tree does not describe the CW2015
	// battery gauge (i2c4 at 0xff3d0000, address 0x62), so register it here.
	// A boot-loader device-tree fixup can replace this board quirk later.
	if (fBase == 0xff3d0000 && !sawGauge) {
		char* cidList[1] = { NULL };
		status_t result = gI2c->register_device(fBus, (i2c_addr)0x62,
			(char*)"cellwise,cw2015", cidList, NULL);
		if (result == B_OK) {
			dprintf("rk_i2c: registered the CW2015 gauge at 0x62 (board"
				" quirk)\n");
		} else {
			ERROR("rk_i2c: CW2015 gauge registration failed: %s\n",
				strerror(result));
		}
	}

	return B_OK;
}


status_t
RkI2c::ExecCommand(i2c_op op, i2c_addr slaveAddress,
	const uint8* cmdBuffer, size_t cmdLength,
	uint8* dataBuffer, size_t dataLength)
{
	if (cmdLength > 3 || (IS_WRITE_OP(op) && cmdLength + dataLength > 28))
		return B_BAD_VALUE;

	// Clear pending interrupts.
	Write32(kRkI2cIpd, kRkI2cIpdAll);

	uint32 con = Read32(kRkI2cCon);
	con &= ~kRkI2cConModeMask;
	con |= IS_WRITE_OP(op) ? kRkI2cConModeTx : kRkI2cConModeRrx;
	con &= ~kRkI2cConNak;
	con |= kRkI2cConAct2Nak;
	Write32(kRkI2cCon, con);

	status_t status = SendStart();
	if (status != B_OK)
		return status;

	if (IS_WRITE_OP(op))
		status = Write(slaveAddress, cmdBuffer, cmdLength, dataBuffer,
			dataLength);
	else
		status = Read(slaveAddress, cmdBuffer, cmdLength, dataBuffer,
			dataLength);

	if (IS_STOP_OP(op))
		SendStop();

	return status;
}


status_t
RkI2c::AcquireBus()
{
	status_t status = mutex_lock(&fLock);
	if (status == B_OK)
		Set32(kRkI2cCon, kRkI2cConEnable);
	return status;
}


void
RkI2c::ReleaseBus()
{
	Clear32(kRkI2cCon, kRkI2cConEnable);
	mutex_unlock(&fLock);
}


status_t
RkI2c::SendStart()
{
	Write32(kRkI2cIpd, kRkI2cIpdStart);
	Set32(kRkI2cCon, kRkI2cConStart);
	status_t status = WaitInterrupt(kRkI2cIpdStart);
	Clear32(kRkI2cCon, kRkI2cConStart);
	return status;
}


void
RkI2c::SendStop()
{
	Write32(kRkI2cIpd, kRkI2cIpdStop);
	Set32(kRkI2cCon, kRkI2cConStop);
	if (WaitInterrupt(kRkI2cIpdStop) != B_OK)
		ERROR("stop condition timed out\n");
	Clear32(kRkI2cCon, kRkI2cConStop);
}


status_t
RkI2c::Write(i2c_addr slaveAddress, const uint8* cmdBuffer, size_t cmdLength,
	const uint8* dataBuffer, size_t dataLength)
{
	// The slave address, the command and the data go out as one transfer.
	uint8 buffer[32];
	size_t length = 0;

	buffer[length++] = (uint8)(slaveAddress << 1);
	for (size_t i = 0; i < cmdLength; i++)
		buffer[length++] = cmdBuffer[i];
	for (size_t i = 0; i < dataLength; i++)
		buffer[length++] = dataBuffer[i];

	for (size_t i = 0; i < length; i += 4) {
		uint32 word = 0;
		for (size_t b = 0; b < 4 && i + b < length; b++)
			word |= (uint32)buffer[i + b] << (b * 8);
		Write32(kRkI2cTxData0 + i, word);
	}

	Write32(kRkI2cMTxCnt, length);
	return WaitInterrupt(kRkI2cIpdMbtf);
}


status_t
RkI2c::Read(i2c_addr slaveAddress, const uint8* cmdBuffer, size_t cmdLength,
	uint8* dataBuffer, size_t dataLength)
{
	Write32(kRkI2cMRxAddr,
		((uint32)slaveAddress << 1) | kRkI2cMRxAddrAddLvld);

	// The command is sent after the repeat start, as "register address".
	uint32 radar = 0;
	for (size_t i = 0; i < cmdLength; i++) {
		radar |= (uint32)cmdBuffer[i] << (i * 8);
		radar |= kRkI2cMRxRAddrSrAddLvld << i;
	}
	Write32(kRkI2cMRxRAddr, radar);

	size_t remaining = dataLength;
	size_t pos = 0;
	bool firstBlock = true;
	uint32 rxdata = 0;

	while (remaining > 0) {
		uint32 chunk = remaining < 32 ? (uint32)remaining : 32;

		// NAK the last byte of the transfer.
		if (remaining <= 32)
			Set32(kRkI2cCon, kRkI2cConNak);
		else
			Clear32(kRkI2cCon, kRkI2cConNak);

		Write32(kRkI2cMRxCnt, chunk);

		status_t status = WaitInterrupt(kRkI2cIpdMbrf);
		if (status != B_OK)
			return status;
		Write32(kRkI2cIpd, kRkI2cIpdMbrf);

		for (uint32 i = 0; i < chunk; i++) {
			if (i % 4 == 0)
				rxdata = Read32(kRkI2cRxData0 + i);
			dataBuffer[pos++] = (uint8)rxdata;
			rxdata >>= 8;
		}

		if (remaining <= 32)
			break;

		// After the first block the transfer continues as a plain read.
		if (firstBlock) {
			Clear32(kRkI2cCon, kRkI2cConModeMask);
			Set32(kRkI2cCon, kRkI2cConModeRx);
			firstBlock = false;
		}

		remaining -= 32;
	}

	return B_OK;
}


status_t
RkI2c::WaitInterrupt(uint32 bit)
{
	for (uint32 i = 0; i < kPollTimeout; i++) {
		uint32 ipd = Read32(kRkI2cIpd);

		// A NAK from the slave is an error, also when the transfer
		// completion bit is set at the same time (as in NetBSD rk_i2c).
		if ((ipd & kRkI2cIpdNakrcv) != 0) {
			Write32(kRkI2cIpd, kRkI2cIpdNakrcv);
			return B_IO_ERROR;
		}

		if ((ipd & bit) != 0)
			return B_OK;
		spin(kPollDelay);
	}

	return B_TIMED_OUT;
}


//	#pragma mark - register access


uint32
RkI2c::Read32(uint32 reg)
{
	return *(volatile uint32*)(fRegs + reg);
}


void
RkI2c::Write32(uint32 reg, uint32 value)
{
	*(volatile uint32*)(fRegs + reg) = value;
}


void
RkI2c::Set32(uint32 reg, uint32 bits)
{
	Write32(reg, Read32(reg) | bits);
}


void
RkI2c::Clear32(uint32 reg, uint32 bits)
{
	Write32(reg, Read32(reg) & ~bits);
}


//	#pragma mark - driver


device_manager_info* gDeviceManager;
i2c_for_controller_interface* gI2c;


i2c_sim_interface gRkI2cDriver = {
	.info = {
		.info = {
			.name = RK_I2C_DRIVER_MODULE_NAME,
		},
		.supports_device = [](device_node* parent) {
			return RkI2c::SupportsDevice(parent);
		},
		.register_device = [](device_node* parent) {
			return RkI2c::RegisterDevice(parent);
		},
		.init_driver = [](device_node* node, void** driverCookie) {
			return RkI2c::InitDriver(node, *(RkI2c**)driverCookie);
		},
		.uninit_driver = [](void* driverCookie) {
			static_cast<RkI2c*>(driverCookie)->UninitDriver();
		},
	},
	.set_i2c_bus = [](i2c_bus_cookie cookie, i2c_bus bus) {
		static_cast<RkI2c*>(cookie)->SetI2cBus(bus);
	},
	.exec_command = [](i2c_bus_cookie cookie, i2c_op op,
		i2c_addr slaveAddress, const void* cmdBuffer, size_t cmdLength,
		void* dataBuffer, size_t dataLength) {
		return static_cast<RkI2c*>(cookie)->ExecCommand(op, slaveAddress,
			(const uint8*)cmdBuffer, cmdLength, (uint8*)dataBuffer,
			dataLength);
	},
	.scan_bus = [](i2c_bus_cookie cookie) {
		return static_cast<RkI2c*>(cookie)->ScanBus();
	},
	.acquire_bus = [](i2c_bus_cookie cookie) {
		return static_cast<RkI2c*>(cookie)->AcquireBus();
	},
	.release_bus = [](i2c_bus_cookie cookie) {
		static_cast<RkI2c*>(cookie)->ReleaseBus();
	},
};


_EXPORT module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&gDeviceManager },
	{ I2C_FOR_CONTROLLER_MODULE_NAME, (module_info**)&gI2c },
	{}
};


_EXPORT module_info* modules[] = {
	(module_info*)&gRkI2cDriver,
	NULL
};
