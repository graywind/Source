/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Register map and transfer sequence follow OpenBSD's sys/dev/fdt/rkiic.c
 * (ISC): the Rockchip I2C controller is driven in master mode by polling.
 */
#ifndef RK_I2C_H
#define RK_I2C_H


#include <i2c.h>
#include <lock.h>

#include <AutoDeleterOS.h>


#define RK_I2C_DRIVER_MODULE_NAME "busses/i2c/rk_i2c/driver_v1"


class RkI2c {
public:
	static float SupportsDevice(device_node* parent);
	static status_t RegisterDevice(device_node* parent);
	static status_t InitDriver(device_node* node, RkI2c*& outDriver);
	void UninitDriver();

	void SetI2cBus(i2c_bus bus);
	status_t ScanBus();
	status_t ExecCommand(i2c_op op,
		i2c_addr slaveAddress, const uint8* cmdBuffer, size_t cmdLength,
		uint8* dataBuffer, size_t dataLength);
	status_t AcquireBus();
	void ReleaseBus();

private:
	status_t InitDriverInt(device_node* node);

	status_t SendStart();
	void SendStop();
	status_t Write(i2c_addr slaveAddress, const uint8* cmdBuffer,
		size_t cmdLength, const uint8* dataBuffer, size_t dataLength);
	status_t Read(i2c_addr slaveAddress, const uint8* cmdBuffer,
		size_t cmdLength, uint8* dataBuffer, size_t dataLength);
	status_t WaitInterrupt(uint32 bit);

	uint32 Read32(uint32 reg);
	void Write32(uint32 reg, uint32 value);
	void Set32(uint32 reg, uint32 bits);
	void Clear32(uint32 reg, uint32 bits);

private:
	struct mutex fLock = MUTEX_INITIALIZER("rk i2c");

	AreaDeleter fRegsArea;
	volatile uint8* fRegs{};
	phys_addr_t fBase{};
	device_node* fFdtNode{};
	i2c_bus fBus{};
};


extern device_manager_info* gDeviceManager;
extern i2c_for_controller_interface* gI2c;


#endif	// RK_I2C_H
