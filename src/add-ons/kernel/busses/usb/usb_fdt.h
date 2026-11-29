/*
 * Copyright 2026 RenkuOS contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Helpers shared by the USB host controller drivers that a device tree can
 * describe, and the board bring-up the RK3399 needs before its controllers
 * see any device.
 */
#ifndef USB_FDT_H
#define USB_FDT_H


#include <bus/FDT.h>
#include <driver_settings.h>
#include <KernelExport.h>

#include <string.h>


static inline fdt_device_module_info*
usb_fdt_get(device_node* node, fdt_device** _dev)
{
	fdt_device_module_info* module;
	if (gDeviceManager->get_driver(node, (driver_module_info**)&module,
			(void**)_dev) != B_OK) {
		return NULL;
	}
	return module;
}


// "compatible" is a list of NUL-separated strings, e.g. the RK3399 DWC3
// node's "rockchip,rk3399-dwc3", "snps,dwc3".
static inline bool
usb_fdt_has_compatible(fdt_device_module_info* module, fdt_device* dev,
	const char* wanted)
{
	int length = 0;
	const char* compatible
		= (const char*)module->get_prop(dev, "compatible", &length);
	if (compatible == NULL)
		return false;

	for (int offset = 0; offset < length;
			offset += (int)strlen(compatible + offset) + 1) {
		if (strcmp(compatible + offset, wanted) == 0)
			return true;
	}
	return false;
}


// RK3399 board bring-up.
//
// The firmware configures the USB controllers and PHYs for its own use and
// then resets them when it hands over, so the controllers come up with their
// ports unpowered or suspended. Linux's dwc3 core, the Rockchip USB2 PHY
// driver and the Pinebook's always-on regulators do the following from the
// device tree; RenkuOS has no PHY or regulator driver for this board yet, so
// the drivers do it themselves. This belongs in a proper driver.
#define RK3399_USB_GRF_BASE		0xff770000
#define RK3399_USB2PHY_SUS_MASK		0x3
#define RK3399_USB2PHY_SUS_ON		0x2

#define RK3399_GPIO1_BASE		0xff730000
#define RK3399_GPIO4_BASE		0xff790000
#define RK3399_GPIO_SWPORT_DR		0x00
#define RK3399_GPIO_SWPORT_DDR		0x04
#define RK3399_GPIO1_VCC5V0_USB		(1u << 13)	// bank 1, B5
#define RK3399_GPIO1_VBUS_5VOUT		(1u << 3)	// bank 1, A3
#define RK3399_GPIO4_VCC5V0_OTG		(1u << 26)	// bank 4, D2

#include "usb_rk3399_tcphy.h"

#define DWC3_GCTL			0xc110
#define DWC3_GCTL_PRTCAPDIR_HOST	(1 << 12)
#define DWC3_GCTL_PRTCAPDIR_MASK	(3 << 12)
#define DWC3_GCTL_CORESOFTRESET		(1 << 11)
#define DWC3_GUCTL1			0xc11c
#define DWC3_GUCTL1_SKIP_TX_IPGAP	(1 << 28)
#define DWC3_GSNPSID			0xc120
#define DWC3_GUCTL			0xc12c
#define DWC3_GUCTL_HOST_AUTO_RETRY	(1 << 14)
#define DWC3_GHWPARAMS0			0xc140
#define DWC3_GUSB2PHYCFG(n)		(0xc200 + (n) * 4)
#define DWC3_GUSB2PHYCFG_SUSPHY		(1 << 6)
#define DWC3_GUSB2PHYCFG_ULPI		(1 << 4)
#define DWC3_GUSB2PHYCFG_LPM		(1 << 8)
#define DWC3_GUSB2PHYCFG_FREECLK	(1 << 30)
#define DWC3_GUSB2PHYCFG_PHYSOFTRST	(1u << 31)
#define DWC3_GUSB3PIPECTL(n)		(0xc2c0 + (n) * 4)
#define DWC3_GUSB3PIPECTL_SUSPHY	(1 << 17)
#define DWC3_GUSB3PIPECTL_DELAY_P1	(1 << 18)
#define DWC3_GUSB3PIPECTL_PHYSOFTRST	(1u << 31)

// The DWC3 wrapper's clocks and reset live in the main CRU (the registers are
// declared in usb_rk3399_tcphy.h). Gate bits read 1 = clock off; a write
// carries its mask in the upper half.
// The xHCI capability registers that precede the DWC3 host init.
#define RK3399_XHCI_HCSPARAMS1		0x04
#define RK3399_XHCI_HCS_MAX_PORTS(x)	(((x) >> 24) & 0xff)
#define RK3399_XHCI_PORTSC(n)		(0x400 + (n) * 0x10)
#define RK3399_XHCI_PS_PP		(1u << 9)


static inline bool
usb_rk3399_usb_address(phys_addr_t address)
{
	// The six controllers the RK3399 describes: two EHCI/OHCI pairs for
	// the USB2 ports and two DWC3 blocks for USB3.
	return (address >= 0xfe380000 && address < 0xfe400000)
		|| address == 0xfe800000 || address == 0xfe900000;
}


static inline void
usb_rk3399_usb_power(void* gpio, uint32 pin)
{
	uint32* dr = (uint32*)((addr_t)gpio + RK3399_GPIO_SWPORT_DR);
	uint32* ddr = (uint32*)((addr_t)gpio + RK3399_GPIO_SWPORT_DDR);

	*dr |= pin;
	*ddr |= pin;
}


// The Type-C rail is normally switched by the FUSB302 role controller, which
// this kernel does not drive. Driving it ourselves makes the board a second
// power source when a self-powered dock is attached, so it stays off unless
// the kernel settings file asks for it:
//
//	usb_type_c_vbus 1
static inline bool
usb_rk3399_type_c_vbus_enabled()
{
	static int enabled = -1;
	if (enabled >= 0)
		return enabled != 0;

	void* settings = load_driver_settings("kernel");
	enabled = settings != NULL
		&& get_driver_boolean_parameter(settings, "usb_type_c_vbus", false,
			true) ? 1 : 0;
	if (settings != NULL)
		unload_driver_settings(settings);

	return enabled != 0;
}


static inline void
usb_rk3399_usb_power_on(void)
{
	// vcc5v0_usb feeds the two port regulators; vcc5v0_otg powers the
	// USB-A port, vbus_5vout the Type-C port.
	static const struct {
		phys_addr_t	base;
		uint32		pin;
		bool		roleControlled;
	} banks[] = {
		{ RK3399_GPIO1_BASE, RK3399_GPIO1_VCC5V0_USB, false },
		{ RK3399_GPIO1_BASE, RK3399_GPIO1_VBUS_5VOUT, true },
		{ RK3399_GPIO4_BASE, RK3399_GPIO4_VCC5V0_OTG, false }
	};

	for (uint32 i = 0; i < B_COUNT_OF(banks); i++) {
		if (banks[i].roleControlled && !usb_rk3399_type_c_vbus_enabled())
			continue;

		void* gpio = NULL;
		if (map_physical_memory("rk3399 usb power", banks[i].base, 0x1000,
				B_ANY_KERNEL_ADDRESS,
				B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &gpio) < B_OK) {
			TRACE_MODULE_ERROR("cannot map the USB power GPIOs\n");
			continue;
		}
		usb_rk3399_usb_power(gpio, banks[i].pin);
	}

	if (usb_rk3399_type_c_vbus_enabled()) {
		TRACE_MODULE_ALWAYS("rk3399: forcing Type-C VBUS on "
			"(usb_type_c_vbus=1)\n");
	}
}


static inline void
usb_rk3399_usb2phy_power_on(void)
{
	// PHY_SUS bits [1:0] = 2 means running, for the OTG port the DWC3
	// controllers use and the host port of the EHCI/OHCI ones. The upper
	// half of the write carries the GRF write mask.
	static const uint32 offsets[] = {
		0xe454,	// u2phy0 OTG
		0xe458,	// u2phy0 host
		0xe464,	// u2phy1 OTG
		0xe468	// u2phy1 host
	};

	void* grf = NULL;
	if (map_physical_memory("rk3399 usb phy", RK3399_USB_GRF_BASE, 0x10000,
			B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &grf) < B_OK) {
		TRACE_MODULE_ERROR("cannot map the GRF\n");
		return;
	}

	for (uint32 i = 0; i < B_COUNT_OF(offsets); i++) {
		uint32* reg = (uint32*)((addr_t)grf + offsets[i]);
		*reg = (*reg & ~RK3399_USB2PHY_SUS_MASK) | RK3399_USB2PHY_SUS_ON
			| (RK3399_USB2PHY_SUS_MASK << 16);
	}
}


// Bring the DWC3 wrapper's clocks and its "usb3-otg" reset up before the core
// is touched. The FreeBSD glue enables the clocks, deasserts the reset and only
// then attaches the core; RenkuOS has no clock driver for this board, so the
// CRU is programmed directly. ACLK_USB3 is shared by both controllers.
static inline void
usb_rk3399_dwc3_wrapper_on(phys_addr_t address, uint32* gate12, uint32* gate30,
	uint32* reset18)
{
	static const struct {
		uint32	clock12;
		uint32	clock30;
		uint32	reset;
	} units[] = {
		// OTG0: aclk_usb3, usb3otg0_ref, usb3otg0_suspend, aclk_usb3otg0,
		// aclk_usb3_rksoc_axi_perf, aclk_usb3_grf.
		{ (1u << 0) | (1u << 1) | (1u << 3),
			(1u << 1) | (1u << 3) | (1u << 4), 1u << 5 },
		// OTG1: aclk_usb3, usb3otg1_ref, usb3otg1_suspend, aclk_usb3otg1,
		// aclk_usb3_rksoc_axi_perf, aclk_usb3_grf.
		{ (1u << 0) | (1u << 2) | (1u << 4),
			(1u << 2) | (1u << 3) | (1u << 4), 1u << 6 }
	};
	const uint32 index = address == 0xfe900000 ? 1 : 0;

	*gate12 = *gate30 = *reset18 = 0;

	void* cru = NULL;
	if (map_physical_memory("rk3399 dwc3 clocks", RK3399_CRU_BASE, 0x1000,
			B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &cru) < B_OK) {
		TRACE_MODULE_ERROR("cannot map the CRU\n");
		return;
	}

	uint32* clock12 = (uint32*)((addr_t)cru + RK3399_CRU_CLKGATE_CON(12));
	uint32* clock30 = (uint32*)((addr_t)cru + RK3399_CRU_CLKGATE_CON(30));
	uint32* reset = (uint32*)((addr_t)cru + RK3399_CRU_SOFTRST_CON(18));

	*clock12 = units[index].clock12 << 16;
	*clock30 = units[index].clock30 << 16;
	*reset = units[index].reset << 16;

	*gate12 = *clock12;
	*gate30 = *clock30;
	*reset18 = *reset;
}


// Put the DWC3 wrapper into host mode and configure its PHY interfaces, as
// the reference glue does before the xHCI block is started. The UTMI width and
// turnaround fields are left as the firmware set them: overriding them with
// the device tree's "utmi_wide" values preceded the first bulk-transfer CRC
// errors seen through the USB-C dock, while the firmware's own values carried
// a USB stick for days. The log line records what was in effect.
//
// Returns the DWC3 revision from GSNPSID, or 0 if the wrapper could not be
// mapped.
static inline uint32
usb_rk3399_dwc3_init(phys_addr_t address, uint64 length)
{
	const uint64 mapLength = length < 0x10000 ? length : 0x10000;

	void* wrapper = NULL;
	if (map_physical_memory("rk3399 dwc3 wrapper", address, mapLength,
			B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &wrapper) < B_OK) {
		TRACE_MODULE_ERROR("cannot map the DWC3 wrapper\n");
		return 0;
	}

	uint32 gate12, gate30, reset18;
	usb_rk3399_dwc3_wrapper_on(address, &gate12, &gate30, &reset18);

	uint32* gctl = (uint32*)((addr_t)wrapper + DWC3_GCTL);
	uint32* guctl = (uint32*)((addr_t)wrapper + DWC3_GUCTL);
	uint32* guctl1 = (uint32*)((addr_t)wrapper + DWC3_GUCTL1);
	uint32* usb2phycfg = (uint32*)((addr_t)wrapper + DWC3_GUSB2PHYCFG(0));
	uint32* usb3pipectl = (uint32*)((addr_t)wrapper + DWC3_GUSB3PIPECTL(0));

	// Core and PHY soft reset, as the FreeBSD DWC3 driver does before host
	// mode: the firmware hands the core over in an unknown state, and the PHY
	// interface configuration does not survive the core reset, so it is
	// re-applied below.
	uint32 resetGctl = *gctl;
	*gctl = resetGctl | DWC3_GCTL_CORESOFTRESET;
	uint32 resetUsb2 = *usb2phycfg | DWC3_GUSB2PHYCFG_PHYSOFTRST;
	*usb2phycfg = resetUsb2;
	uint32 resetUsb3 = *usb3pipectl | DWC3_GUSB3PIPECTL_PHYSOFTRST;
	*usb3pipectl = resetUsb3;
	snooze(1000);
	*usb2phycfg = resetUsb2 & ~DWC3_GUSB2PHYCFG_PHYSOFTRST;
	*usb3pipectl = resetUsb3 & ~DWC3_GUSB3PIPECTL_PHYSOFTRST;
	*gctl = resetGctl & ~DWC3_GCTL_CORESOFTRESET;

	uint32 config = *usb2phycfg;
	config &= ~(DWC3_GUSB2PHYCFG_SUSPHY | DWC3_GUSB2PHYCFG_ULPI
		| DWC3_GUSB2PHYCFG_LPM | DWC3_GUSB2PHYCFG_FREECLK);
	*usb2phycfg = config;

	*usb3pipectl &= ~(DWC3_GUSB3PIPECTL_SUSPHY
		| DWC3_GUSB3PIPECTL_DELAY_P1);

	*guctl |= DWC3_GUCTL_HOST_AUTO_RETRY;
	*guctl1 |= DWC3_GUCTL1_SKIP_TX_IPGAP;

	*gctl = (*gctl & ~DWC3_GCTL_PRTCAPDIR_MASK) | DWC3_GCTL_PRTCAPDIR_HOST;

	// The Linux DWC3 host glue switches the root hub ports off as soon as the
	// core is in host mode, before the xHCI block is reset, to avoid a VBUS
	// glitch. The hub driver powers them again afterwards.
	uint8* registers = (uint8*)wrapper;
	const uint32 operational = registers[0];
	const uint32 ports = RK3399_XHCI_HCS_MAX_PORTS(
		*(uint32*)(registers + RK3399_XHCI_HCSPARAMS1));
	for (uint32 i = 0; i < ports; i++) {
		uint32* portsc = (uint32*)(registers + operational
			+ RK3399_XHCI_PORTSC(i));
		*portsc &= ~RK3399_XHCI_PS_PP;
	}

	// One line per controller for bring-up: the IP ID and the state the
	// firmware left the PHY interfaces in.
	TRACE_MODULE_ALWAYS("rk3399: %#lx GSNPSID %#08" B_PRIx32
		" GHWPARAMS0 %#08" B_PRIx32 " GCTL %#08" B_PRIx32
		" GUSB2PHYCFG %#08" B_PRIx32 " GUSB3PIPECTL %#08" B_PRIx32
		" CLKGATE12 %#08" B_PRIx32 " CLKGATE30 %#08" B_PRIx32
		" SOFTRST18 %#08" B_PRIx32 "\n",
		(ulong)address,
		*(uint32*)((addr_t)wrapper + DWC3_GSNPSID),
		*(uint32*)((addr_t)wrapper + DWC3_GHWPARAMS0),
		*gctl, *usb2phycfg, *usb3pipectl, gate12, gate30, reset18);

	return *(uint32*)((addr_t)wrapper + DWC3_GSNPSID) & 0xffff;
}


// Once the host block runs, the core may suspend the USB3 PIPE again; the
// Linux host glue does this from its xHCI start callback. The board disables
// USB2 PHY suspend (snps,dis_u2_susphy_quirk), so only the USB3 side is put
// back.
static inline void
usb_rk3399_dwc3_susphy_enable(phys_addr_t address)
{
	void* wrapper = NULL;
	if (map_physical_memory("rk3399 dwc3 pipe", address, 0x10000,
			B_ANY_KERNEL_ADDRESS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &wrapper) < B_OK)
		return;

	uint32* pipectl = (uint32*)((addr_t)wrapper + DWC3_GUSB3PIPECTL(0));
	*pipectl |= DWC3_GUSB3PIPECTL_SUSPHY;
}


// Board bring-up for one controller, if it is one of the RK3399's. Returns
// the DWC3 revision for the DWC3 controllers, 0 otherwise.
static inline uint32
usb_rk3399_setup(phys_addr_t address, uint64 length)
{
	if (!usb_rk3399_usb_address(address))
		return 0;

	usb_rk3399_usb_power_on();
	usb_rk3399_usb2phy_power_on();

	// Only the DWC3 controllers have a wrapper at the register base. The
	// first one's SuperSpeed lanes go through the Type-C PHY, which has to be
	// up before the core starts.
	uint32 revision = 0;
	if (address == 0xfe800000 || address == 0xfe900000) {
		// Take the PIPE out of suspend before the Type-C PHY starts: the PHY
		// holds its PLL until the controller's pipe is live.
		revision = usb_rk3399_dwc3_init(address, length);

		if (address == 0xfe800000) {
			status_t status = usb_rk3399_tcphy_usb3_on(RK3399_USB_GRF_BASE);
			if (status == B_OK)
				TRACE_MODULE_ALWAYS("rk3399: Type-C PHY USB3 ready\n");
			else
				TRACE_MODULE_ALWAYS("rk3399: Type-C PHY USB3 unavailable: %s\n",
					strerror(status));
		}
	}

	return revision;
}


#endif	// USB_FDT_H
