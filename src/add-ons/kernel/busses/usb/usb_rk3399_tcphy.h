/*
 * Copyright 2026 RenkuOS contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 * SPDX-License-Identifier: MIT
 *
 * Bring-up of the RK3399 Type-C PHY's USB3 half, for the USB-C port's
 * SuperSpeed lanes. The sequence, register offsets and values are ported from
 * NetBSD's sys/arch/arm/rockchip/rk_tcphy.c (BSD-2-Clause), which came from
 * FreeBSD's rktcphy.c by Emmanuel Vadot. The clock, reset and power domain
 * bits are from the RK3399 clock tree and PMU, as recorded in the hardware
 * notes (hw-behavior/cru-clocks.md and the RK3399 domain table).
 */
#ifndef USB_RK3399_TCPHY_H
#define USB_RK3399_TCPHY_H

#include <KernelExport.h>
#include <OS.h>


#define RK3399_CRU_BASE			0xff760000
#define RK3399_PMU_BASE			0xff310000
#define RK3399_TCPHY0_BASE		0xff7c0000
#define RK3399_TCPHY0_SIZE		0x40000

// CRU registers. The hiword write mask applies to all of them; a gate bit is
// 1 = clock off, a reset bit is 1 = asserted.
#define RK3399_CRU_CLKSEL_CON(n)	(0x0100 + (n) * 4)
#define RK3399_CRU_SOFTRST_CON(n)	(0x0400 + (n) * 4)
#define RK3399_CRU_CLKGATE_CON(n)	(0x0300 + (n) * 4)

// PMU power domain control and status; 1 = powered down.
#define RK3399_PMU_PWRDN_CON		0x14
#define RK3399_PMU_PWRDN_ST		0x18
#define RK3399_PMU_PD_TCPD0		8

// GRF, offsets from the syscon base (0xff770000).
#define RK3399_GRF_USB3OTG_CON1(x)	(0x2430 + (0x10 * (x)) + 0x4)
#define RK3399_USB3OTG_CON1_U3_DIS	(1 << 0)
#define RK3399_GRF_USB3PHY_CON0(x)	(0x0e580 + (0xc * (x)))
#define RK3399_USB3PHY_CON0_USB2_ONLY	(1 << 3)

// Type-C PHY registers, offsets in the 0xff7c0000 window.
#define TCPHY_PMA_LANE_CFG		(0xc000 << 2)
#define TCPHY_PIN_ASSIGN_D_F		0x5100
#define TCPHY_DP_MODE_CTL		(0xc008 << 2)
#define TCPHY_DP_MODE_ENTER_A2		0xc104
#define TCPHY_PMA_CMN_CTRL1		(0xc800 << 2)
#define TCPHY_PMA_CMN_CTRL1_READY	(1 << 0)

#define TCPHY_CMN_PLL0_VCOCAL_INIT	(0x84 << 2)
#define TCPHY_CMN_PLL0_VCOCAL_ITER	(0x85 << 2)
#define TCPHY_CMN_PLL0_INTDIV		(0x94 << 2)
#define TCPHY_CMN_PLL0_FRACDIV		(0x95 << 2)
#define TCPHY_CMN_PLL0_HIGH_THR		(0x96 << 2)
#define TCPHY_CMN_PLL0_DSM_DIAG		(0x97 << 2)
#define TCPHY_CMN_PLL0_SS_CTRL1		(0x98 << 2)
#define TCPHY_CMN_PLL0_SS_CTRL2		(0x99 << 2)
#define TCPHY_CMN_DIAG_PLL0_FBH_OVRD	(0x1c0 << 2)
#define TCPHY_CMN_DIAG_PLL0_FBL_OVRD	(0x1c1 << 2)
#define TCPHY_CMN_DIAG_PLL0_OVRD	(0x1c2 << 2)
#define TCPHY_CMN_DIAG_PLL0_V2I_TUNE	(0x1c5 << 2)
#define TCPHY_CMN_DIAG_PLL0_CP_TUNE	(0x1c6 << 2)
#define TCPHY_CMN_DIAG_PLL0_LF_PROG	(0x1c7 << 2)
#define TCPHY_CMN_DIAG_HSCLK_SEL	(0x1e0 << 2)
#define TCPHY_CMN_DIAG_HSCLK_SEL_PLL_CONFIG	0x30
#define TCPHY_CMN_DIAG_HSCLK_SEL_PLL_MASK	0x33

#define TCPHY_TX_TXCC_MGNFS_MULT_000(lane)	((0x4050 | ((lane) << 9)) << 2)
#define TCPHY_XCVR_DIAG_BIDI_CTRL(lane)		((0x40e8 | ((lane) << 9)) << 2)
#define TCPHY_XCVR_DIAG_LANE_FCM_EN_MGN(lane)	((0x40f2 | ((lane) << 9)) << 2)
#define TCPHY_TX_PSC_A0(lane)			((0x4100 | ((lane) << 9)) << 2)
#define TCPHY_TX_PSC_A1(lane)			((0x4101 | ((lane) << 9)) << 2)
#define TCPHY_TX_PSC_A2(lane)			((0x4102 | ((lane) << 9)) << 2)
#define TCPHY_TX_PSC_A3(lane)			((0x4103 | ((lane) << 9)) << 2)
#define TCPHY_TX_RCVDET_EN_TMR(lane)		((0x4122 | ((lane) << 9)) << 2)
#define TCPHY_TX_RCVDET_ST_TMR(lane)		((0x4123 | ((lane) << 9)) << 2)

#define TCPHY_RX_PSC_A0(lane)			((0x8000 | ((lane) << 9)) << 2)
#define TCPHY_RX_PSC_A1(lane)			((0x8001 | ((lane) << 9)) << 2)
#define TCPHY_RX_PSC_A2(lane)			((0x8002 | ((lane) << 9)) << 2)
#define TCPHY_RX_PSC_A3(lane)			((0x8003 | ((lane) << 9)) << 2)
#define TCPHY_RX_PSC_CAL(lane)			((0x8006 | ((lane) << 9)) << 2)
#define TCPHY_RX_PSC_RDY(lane)			((0x8007 | ((lane) << 9)) << 2)
#define TCPHY_RX_SIGDET_HL_FILT_TMR(lane)	((0x8090 | ((lane) << 9)) << 2)
#define TCPHY_RX_REE_CTRL_DATA_MASK(lane)	((0x81bb | ((lane) << 9)) << 2)
#define TCPHY_RX_DIAG_SIGDET_TUNE(lane)		((0x81dc | ((lane) << 9)) << 2)

// PLL1 (the DisplayPort half of the common block) and the DP lane registers.
// Linux configures both even in USB3-only mode, and the PHY only reports its
// common block ready afterwards on this board.
#define TCPHY_DP_CLK_CTL		(0xc009 << 2)
#define TCPHY_PLLSM1_USER_DEF_CTRL	(0x37 << 2)
#define TCPHY_CMN_PLL1_VCOCAL_START	(0xa1 << 2)
#define TCPHY_CMN_PLL1_VCOCAL_INIT	(0xa4 << 2)
#define TCPHY_CMN_PLL1_VCOCAL_ITER	(0xa5 << 2)
#define TCPHY_CMN_PLL1_INTDIV		(0xb4 << 2)
#define TCPHY_CMN_PLL1_FRACDIV		(0xb5 << 2)
#define TCPHY_CMN_PLL1_HIGH_THR		(0xb6 << 2)
#define TCPHY_CMN_PLL1_DSM_DIAG		(0xb7 << 2)
#define TCPHY_CMN_PLL1_SS_CTRL1		(0xb8 << 2)
#define TCPHY_CMN_PLL1_SS_CTRL2		(0xb9 << 2)
#define TCPHY_CMN_DIAG_PLL1_FBH_OVRD	(0x1d0 << 2)
#define TCPHY_CMN_DIAG_PLL1_FBL_OVRD	(0x1d1 << 2)
#define TCPHY_CMN_DIAG_PLL1_OVRD	(0x1d2 << 2)
#define TCPHY_CMN_DIAG_PLL1_V2I_TUNE	(0x1d5 << 2)
#define TCPHY_CMN_DIAG_PLL1_CP_TUNE	(0x1d6 << 2)
#define TCPHY_CMN_DIAG_PLL1_LF_PROG	(0x1d7 << 2)
#define TCPHY_CMN_DIAG_PLL1_PTATIS_TUNE1 (0x1d8 << 2)
#define TCPHY_CMN_DIAG_PLL1_PTATIS_TUNE2 (0x1d9 << 2)
#define TCPHY_CMN_DIAG_PLL1_INCLK_CTRL	(0x1da << 2)

#define TCPHY_XCVR_PSM_RCTRL(lane)	((0x4001 | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_CAL_SCLR_MULT(lane)	((0x4047 | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_CPOST_MULT_00(lane)	((0x404c | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_CPOST_MULT_01(lane)	((0x404d | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_CPOST_MULT_10(lane)	((0x404e | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_CPOST_MULT_11(lane)	((0x404f | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_MGNFS_MULT_001(lane)	((0x4051 | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_MGNFS_MULT_010(lane)	((0x4052 | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_MGNFS_MULT_011(lane)	((0x4053 | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_MGNFS_MULT_100(lane)	((0x4054 | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_MGNFS_MULT_101(lane)	((0x4055 | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_MGNFS_MULT_110(lane)	((0x4056 | ((lane) << 9)) << 2)
#define TCPHY_TX_TXCC_MGNFS_MULT_111(lane)	((0x4057 | ((lane) << 9)) << 2)
#define TCPHY_XCVR_DIAG_PLLDRC_CTRL(lane)	((0x40e0 | ((lane) << 9)) << 2)
#define TCPHY_TX_DIAG_TX_DRV(lane)	((0x41e1 | ((lane) << 9)) << 2)


// Rate of an RK3399 CRU PLL from its registers, per the field layout the
// clock drivers use: con0 fbdiv, con1 refdiv/postdiv1/postdiv2, con2 fracdiv,
// con3 dsmpd. A zero postdiv means divide by one.
static inline uint32
usb_rk3399_pll_rate(volatile uint32* cru, uint32 offset)
{
	uint32 con0 = cru[offset / 4];
	uint32 con1 = cru[(offset + 4) / 4];
	uint32 con2 = cru[(offset + 8) / 4];
	uint32 con3 = cru[(offset + 12) / 4];

	uint32 fbdiv = con0 & 0xfff;
	uint32 postdiv1 = (con1 >> 12) & 7;
	uint32 postdiv2 = (con1 >> 6) & 7;
	uint32 refdiv = con1 & 0x3f;
	uint32 frac = con2 & 0xffffff;
	bool dsmpd = (con3 & (1 << 12)) != 0;

	if (postdiv1 == 0)
		postdiv1 = 1;
	if (postdiv2 == 0)
		postdiv2 = 1;
	if (refdiv == 0)
		refdiv = 1;

	uint64 vco = (uint64)24000000 * fbdiv / refdiv;
	if (!dsmpd)
		vco += (24000000ull * frac) >> 24;

	return (uint32)(vco / postdiv1 / postdiv2);
}

// Order writes between different peripheral regions. Uncached mappings post
// their stores, and arm64 does not order them across devices; without this the
// PHY reset could be released before its configuration reached the PHY.
static inline void
usb_rk3399_mmio_barrier()
{
#if defined(__aarch64__)
	__asm__ __volatile__("dsb sy" : : : "memory");
#else
	__sync_synchronize();
#endif
}


static inline status_t
usb_rk3399_map(phys_addr_t base, size_t size, volatile uint32** _regs,
	area_id* _area)
{
	void* address = NULL;
	area_id area = map_physical_memory("rk3399 tcphy", base, size,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&address);
	if (area < B_OK)
		return area;

	*_regs = (volatile uint32*)address;
	*_area = area;
	return B_OK;
}


/*!	PLL1 and the DP lanes: the common block only comes up once both halves
	are configured, even when only USB3 is wanted.
*/
static inline void
usb_rk3399_tcphy_cfg_dp_pll(volatile uint32* phy)
{
	// PLL clock and PLL enable, RBR data rate.
	phy[TCPHY_DP_CLK_CTL / 4] = 0x2405;

	phy[TCPHY_CMN_PLL1_VCOCAL_INIT / 4] = 0xf0;
	phy[TCPHY_CMN_PLL1_VCOCAL_ITER / 4] = 0x18;
	phy[TCPHY_CMN_PLL1_VCOCAL_START / 4] = 0x30b9;
	phy[TCPHY_CMN_PLL1_INTDIV / 4] = 0x21c;
	phy[TCPHY_CMN_PLL1_FRACDIV / 4] = 0;
	phy[TCPHY_CMN_PLL1_HIGH_THR / 4] = 0x5;
	phy[TCPHY_CMN_PLL1_SS_CTRL1 / 4] = 0x35;
	phy[TCPHY_CMN_PLL1_SS_CTRL2 / 4] = 0x7f1e;
	phy[TCPHY_CMN_PLL1_DSM_DIAG / 4] = 0x20;
	phy[TCPHY_PLLSM1_USER_DEF_CTRL / 4] = 0;
	phy[TCPHY_CMN_DIAG_PLL1_OVRD / 4] = 0;
	phy[TCPHY_CMN_DIAG_PLL1_FBH_OVRD / 4] = 0;
	phy[TCPHY_CMN_DIAG_PLL1_FBL_OVRD / 4] = 0;
	phy[TCPHY_CMN_DIAG_PLL1_V2I_TUNE / 4] = 0x6;
	phy[TCPHY_CMN_DIAG_PLL1_CP_TUNE / 4] = 0x45;
	phy[TCPHY_CMN_DIAG_PLL1_LF_PROG / 4] = 0x8;
	phy[TCPHY_CMN_DIAG_PLL1_PTATIS_TUNE1 / 4] = 0x100;
	phy[TCPHY_CMN_DIAG_PLL1_PTATIS_TUNE2 / 4] = 0x7;
	phy[TCPHY_CMN_DIAG_PLL1_INCLK_CTRL / 4] = 0x4;
}


// Park a lane on the DP side; USB3-only mode still configures the spare lanes.
static inline void
usb_rk3399_tcphy_cfg_dp_lane(volatile uint32* phy, uint32 lane)
{
	phy[TCPHY_XCVR_PSM_RCTRL(lane) / 4] = 0xbefc;
	phy[TCPHY_TX_PSC_A0(lane) / 4] = 0x6799;
	phy[TCPHY_TX_PSC_A1(lane) / 4] = 0x6798;
	phy[TCPHY_TX_PSC_A2(lane) / 4] = 0x98;
	phy[TCPHY_TX_PSC_A3(lane) / 4] = 0x98;

	phy[TCPHY_TX_TXCC_MGNFS_MULT_000(lane) / 4] = 0;
	phy[TCPHY_TX_TXCC_MGNFS_MULT_001(lane) / 4] = 0;
	phy[TCPHY_TX_TXCC_MGNFS_MULT_010(lane) / 4] = 0;
	phy[TCPHY_TX_TXCC_MGNFS_MULT_011(lane) / 4] = 0;
	phy[TCPHY_TX_TXCC_MGNFS_MULT_100(lane) / 4] = 0;
	phy[TCPHY_TX_TXCC_MGNFS_MULT_101(lane) / 4] = 0;
	phy[TCPHY_TX_TXCC_MGNFS_MULT_110(lane) / 4] = 0;
	phy[TCPHY_TX_TXCC_MGNFS_MULT_111(lane) / 4] = 0;

	phy[TCPHY_TX_TXCC_CPOST_MULT_10(lane) / 4] = 0;
	phy[TCPHY_TX_TXCC_CPOST_MULT_01(lane) / 4] = 0;
	phy[TCPHY_TX_TXCC_CPOST_MULT_00(lane) / 4] = 0;
	phy[TCPHY_TX_TXCC_CPOST_MULT_11(lane) / 4] = 0;

	phy[TCPHY_TX_TXCC_CAL_SCLR_MULT(lane) / 4] = 0x128;
	phy[TCPHY_TX_DIAG_TX_DRV(lane) / 4] = 0x400;

	uint32 value = phy[TCPHY_XCVR_DIAG_PLLDRC_CTRL(lane) / 4];
	phy[TCPHY_XCVR_DIAG_PLLDRC_CTRL(lane) / 4] = (value & 0x8fff) | 0x6000;
}


/*!	Bring up the Type-C PHY's USB3 half so the DWC3 core can train
	SuperSpeed. Returns B_OK only when the PHY's PLL reported ready; the power
	domain is verified first so an unpowered block is never accessed.
*/
static inline status_t
usb_rk3399_tcphy_usb3_on(phys_addr_t grfBase)
{
	volatile uint32* regs;
	area_id area;

	// The PHY's power domain, PD_TCPD0. A domain that refuses to come up means
	// its blocks must not be touched at all.
	status_t status = usb_rk3399_map(RK3399_PMU_BASE, 0x1000, &regs, &area);
	if (status != B_OK)
		return status;

	if ((regs[RK3399_PMU_PWRDN_ST / 4] & (1u << RK3399_PMU_PD_TCPD0)) != 0) {
		regs[RK3399_PMU_PWRDN_CON / 4]
			= (1u << (RK3399_PMU_PD_TCPD0 + 16));
		bool up = false;
		for (int i = 0; i < 1000; i++) {
			if ((regs[RK3399_PMU_PWRDN_ST / 4]
					& (1u << RK3399_PMU_PD_TCPD0)) == 0) {
				up = true;
				break;
			}
			snooze(10);
		}
		if (!up) {
			delete_area(area);
			TRACE_MODULE_ERROR("tcphy: power domain TCPD0 did not come up\n");
			return B_TIMED_OUT;
		}
	}
	delete_area(area);

	// Clocks first, with the PHY and its pipe held in reset.
	status = usb_rk3399_map(RK3399_CRU_BASE, 0x1000, &regs, &area);
	if (status != B_OK)
		return status;

	regs[RK3399_CRU_SOFTRST_CON(9) / 4] = (((1u << 4) | (1u << 5)) << 16)
		| ((1u << 4) | (1u << 5));
	regs[RK3399_CRU_SOFTRST_CON(20) / 4] = (1u << (12 + 16)) | (1u << 12);

	// SCLK_UPHY0_TCPDPHY_REF (gate bit 4) and SCLK_UPHY0_TCPDCORE (bit 5).
	regs[RK3399_CRU_CLKGATE_CON(13) / 4] = ((1u << 4) | (1u << 5)) << 16;
	// PCLK_UPHY0_TCPHY (bit 5) and PCLK_UPHY0_TCPD (bit 6) of the next gate
	// register; the register interface needs both.
	regs[RK3399_CRU_CLKGATE_CON(21) / 4] = ((1u << 5) | (1u << 6)) << 16;


	// CLKSEL_CON(64) carries both Type-C PHY clocks: SCLK_UPHY0_TCPDPHY_REF
	// (mux bit 15 = xin24m, divider bits 12:8 = 0, so 24 MHz) and
	// SCLK_UPHY0_TCPDCORE. The reference must be the 24 MHz crystal: the PHY
	// PLL cannot lock off the 32 kHz alternative. For the core clock the
	// state machine expects 50 MHz; pick the source and divider closest to
	// it. The working board runs from an 800 MHz CPLL (/16), while this
	// firmware leaves CPLL at 768.6 MHz and GPLL can be a better match;
	// reprogramming CPLL would disturb the clocks it feeds.
	uint32 cpllRate = usb_rk3399_pll_rate(regs, 0x60);
	uint32 gpllRate = usb_rk3399_pll_rate(regs, 0x80);

	uint32 bestMux = 2, bestDiv = 15, bestError = 0xffffffff;
	const struct { uint32 mux; uint32 rate; } sources[] = {
		{ 2, cpllRate }, { 3, gpllRate }
	};
	for (uint32 i = 0; i < B_COUNT_OF(sources); i++) {
		if (sources[i].rate < 48000000 || sources[i].rate > 1600000000)
			continue;
		uint32 divisor = (sources[i].rate + 25000000) / 50000000;
		if (divisor < 1)
			divisor = 1;
		if (divisor > 32)
			divisor = 32;
		uint32 actual = sources[i].rate / divisor;
		uint32 error = actual > 50000000 ? actual - 50000000
			: 50000000 - actual;
		if (error < bestError) {
			bestError = error;
			bestMux = sources[i].mux;
			bestDiv = divisor - 1;
		}
	}

	regs[RK3399_CRU_CLKSEL_CON(64) / 4] = (0x9fdfu << 16)
		| (bestMux << 6) | bestDiv;
	TRACE_MODULE_ALWAYS("tcphy: cpll %" B_PRIu32 " gpll %" B_PRIu32
		" core %" B_PRIu32 " Hz, CLKSEL_CON(64) %#08" B_PRIx32 "\n",
		cpllRate, gpllRate,
		(bestMux == 2 ? cpllRate : gpllRate) / (bestDiv + 1),
		regs[RK3399_CRU_CLKSEL_CON(64) / 4]);

	// Release the register interface's reset and let it settle before the
	// PHY registers are touched.
	regs[RK3399_CRU_SOFTRST_CON(20) / 4] = (1u << (12 + 16));

	TRACE_MODULE_ALWAYS("tcphy: gates %#08" B_PRIx32 "/%#08" B_PRIx32
		" resets %#08" B_PRIx32 "/%#08" B_PRIx32 "\n",
		regs[RK3399_CRU_CLKGATE_CON(13) / 4],
		regs[RK3399_CRU_CLKGATE_CON(21) / 4],
		regs[RK3399_CRU_SOFTRST_CON(9) / 4],
		regs[RK3399_CRU_SOFTRST_CON(20) / 4]);

	usb_rk3399_mmio_barrier();
	delete_area(area);
	snooze(1000);

	// Let the core drive USB3 and the PHY use its SuperSpeed lanes.
	status = usb_rk3399_map(grfBase, 0x10000, &regs, &area);
	if (status != B_OK)
		return status;
	regs[RK3399_GRF_USB3PHY_CON0(0) / 4] = RK3399_USB3PHY_CON0_USB2_ONLY << 16;
	regs[RK3399_GRF_USB3OTG_CON1(0) / 4] = RK3399_USB3OTG_CON1_U3_DIS << 16;
	// Connector direction: normal orientation (bit 0 of 0xe580).
	regs[RK3399_GRF_USB3PHY_CON0(0) / 4] |= (1u << 16);
	// external_psm (0xe588 bit 14, write enable 30): the working state has
	// this set, and it selects the PMA state machine's clock.
	regs[0xe588 / 4] = (1u << (14 + 16)) | (1u << 14);
	TRACE_MODULE_ALWAYS("tcphy: GRF 0xe580 %#08" B_PRIx32 " 0xe588 %#08"
		B_PRIx32 " 0x2434 %#08" B_PRIx32 " 0x6268 %#08" B_PRIx32 "\n",
		regs[0xe580 / 4], regs[0xe588 / 4], regs[0x2434 / 4],
		regs[0x6268 / 4]);
	usb_rk3399_mmio_barrier();
	delete_area(area);

	status = usb_rk3399_map(RK3399_TCPHY0_BASE, RK3399_TCPHY0_SIZE, &regs,
		&area);
	if (status != B_OK)
		return status;

	// 24 MHz configuration and PLL.
	regs[TCPHY_PMA_CMN_CTRL1 / 4] = 0x830;
	for (uint32 lane = 0; lane < 4; lane++) {
		regs[TCPHY_XCVR_DIAG_LANE_FCM_EN_MGN(lane) / 4] = 0x90;
		regs[TCPHY_TX_RCVDET_EN_TMR(lane) / 4] = 0x960;
		regs[TCPHY_TX_RCVDET_ST_TMR(lane) / 4] = 0x30;
	}

	uint32 hsclk = regs[TCPHY_CMN_DIAG_HSCLK_SEL / 4];
	hsclk = (hsclk & ~TCPHY_CMN_DIAG_HSCLK_SEL_PLL_MASK)
		| TCPHY_CMN_DIAG_HSCLK_SEL_PLL_CONFIG;
	regs[TCPHY_CMN_DIAG_HSCLK_SEL / 4] = hsclk;

	regs[TCPHY_CMN_PLL0_VCOCAL_INIT / 4] = 0xf0;
	regs[TCPHY_CMN_PLL0_VCOCAL_ITER / 4] = 0x18;
	regs[TCPHY_CMN_PLL0_INTDIV / 4] = 0xd0;
	regs[TCPHY_CMN_PLL0_FRACDIV / 4] = 0x4a4a;
	regs[TCPHY_CMN_PLL0_HIGH_THR / 4] = 0x34;
	regs[TCPHY_CMN_PLL0_SS_CTRL1 / 4] = 0x1ee;
	regs[TCPHY_CMN_PLL0_SS_CTRL2 / 4] = 0x7f03;
	regs[TCPHY_CMN_PLL0_DSM_DIAG / 4] = 0x20;
	regs[TCPHY_CMN_DIAG_PLL0_OVRD / 4] = 0;
	regs[TCPHY_CMN_DIAG_PLL0_FBH_OVRD / 4] = 0;
	regs[TCPHY_CMN_DIAG_PLL0_FBL_OVRD / 4] = 0;
	regs[TCPHY_CMN_DIAG_PLL0_V2I_TUNE / 4] = 0x7;
	regs[TCPHY_CMN_DIAG_PLL0_CP_TUNE / 4] = 0x45;
	regs[TCPHY_CMN_DIAG_PLL0_LF_PROG / 4] = 0x8;

	usb_rk3399_tcphy_cfg_dp_pll(regs);

	// Transmit and receive lanes.
	regs[TCPHY_TX_PSC_A0(0) / 4] = 0x7799;
	regs[TCPHY_TX_PSC_A1(0) / 4] = 0x7798;
	regs[TCPHY_TX_PSC_A2(0) / 4] = 0x5098;
	regs[TCPHY_TX_PSC_A3(0) / 4] = 0x5098;
	regs[TCPHY_TX_TXCC_MGNFS_MULT_000(0) / 4] = 0x0;
	regs[TCPHY_XCVR_DIAG_BIDI_CTRL(0) / 4] = 0xbf;

	regs[TCPHY_RX_PSC_A0(1) / 4] = 0xa6fd;
	regs[TCPHY_RX_PSC_A1(1) / 4] = 0xa6fd;
	regs[TCPHY_RX_PSC_A2(1) / 4] = 0xa410;
	regs[TCPHY_RX_PSC_A3(1) / 4] = 0x2410;
	regs[TCPHY_RX_PSC_CAL(1) / 4] = 0x23ff;
	regs[TCPHY_RX_SIGDET_HL_FILT_TMR(1) / 4] = 0x13;
	regs[TCPHY_RX_REE_CTRL_DATA_MASK(1) / 4] = 0x03e7;
	regs[TCPHY_RX_DIAG_SIGDET_TUNE(1) / 4] = 0x1004;
	regs[TCPHY_RX_PSC_RDY(1) / 4] = 0x2010;
	regs[TCPHY_XCVR_DIAG_BIDI_CTRL(1) / 4] = 0xfb;

	usb_rk3399_tcphy_cfg_dp_lane(regs, 2);
	usb_rk3399_tcphy_cfg_dp_lane(regs, 3);

	// Pin assignment D/F. This is a fixed lane mapping, so SuperSpeed works
	// with the plug in that orientation only until an orientation switch
	// exists.
	regs[TCPHY_PMA_LANE_CFG / 4] = TCPHY_PIN_ASSIGN_D_F;
	regs[TCPHY_DP_MODE_CTL / 4] = TCPHY_DP_MODE_ENTER_A2;
	usb_rk3399_mmio_barrier();

	// Release the PHY core so its PLL and state machine can start, then poll
	// the common ready bit. The pipe stays in reset until afterwards.
	delete_area(area);

	status = usb_rk3399_map(RK3399_CRU_BASE, 0x1000, &regs, &area);
	if (status != B_OK)
		return status;
	regs[RK3399_CRU_SOFTRST_CON(9) / 4] = (1u << (5 + 16));
	usb_rk3399_mmio_barrier();
	delete_area(area);

	status = usb_rk3399_map(RK3399_TCPHY0_BASE, RK3399_TCPHY0_SIZE, &regs,
		&area);
	if (status != B_OK)
		return status;

	bool ready = false;
	for (int i = 0; i < 10000; i++) {
		if ((regs[TCPHY_PMA_CMN_CTRL1 / 4]
				& TCPHY_PMA_CMN_CTRL1_READY) != 0) {
			ready = true;
			break;
		}
		snooze(10);
	}

	// The working state has bandgap 0x3 and both PLL state machines at 0x64.
	TRACE_MODULE_ALWAYS("tcphy: CMN_CTRL1 %#08" B_PRIx32 " bandgap %#08"
		B_PRIx32 " pllsm0 %#08" B_PRIx32 " pllsm1 %#08" B_PRIx32 "\n",
		regs[TCPHY_PMA_CMN_CTRL1 / 4], regs[0x84 / 4], regs[0xb0 / 4],
		regs[0xd0 / 4]);
	delete_area(area);

	if (!ready) {
		TRACE_MODULE_ERROR("tcphy: common block did not become ready\n");
		// Back to the reset state the error path leaves behind.
		status = usb_rk3399_map(RK3399_CRU_BASE, 0x1000, &regs, &area);
		if (status == B_OK) {
			regs[RK3399_CRU_SOFTRST_CON(9) / 4] = (1u << (5 + 16)) | (1u << 5);
			regs[RK3399_CRU_SOFTRST_CON(20) / 4]
				= (1u << (12 + 16)) | (1u << 12);
			usb_rk3399_mmio_barrier();
			delete_area(area);
		}
		return B_TIMED_OUT;
	}

	// Release the pipe.
	status = usb_rk3399_map(RK3399_CRU_BASE, 0x1000, &regs, &area);
	if (status != B_OK)
		return status;
	regs[RK3399_CRU_SOFTRST_CON(9) / 4] = (1u << (4 + 16));
	usb_rk3399_mmio_barrier();
	delete_area(area);

	// The pipe has to report ready before the host port is enabled.
	status = usb_rk3399_map(grfBase, 0x10000, &regs, &area);
	if (status != B_OK)
		return status;
	usb_rk3399_mmio_barrier();

	bool pipeReady = false;
	for (int i = 0; i < 1000; i++) {
		if ((regs[0xe5c0 / 4] & 1u) == 0) {
			pipeReady = true;
			break;
		}
		snooze(10);
	}
	if (pipeReady) {
		// usb3_host_port: bit 12, write enable in bit 28.
		regs[0x2434 / 4] = (1u << (12 + 16)) | (1u << 12);
		usb_rk3399_mmio_barrier();
	}

	TRACE_MODULE_ALWAYS("tcphy: pipe %s, GRF pipe status %#08" B_PRIx32
		" host port %#08" B_PRIx32 "\n", pipeReady ? "ready" : "stuck",
		regs[0xe5c0 / 4], regs[0x2434 / 4]);
	delete_area(area);

	return pipeReady ? B_OK : B_TIMED_OUT;
}


#endif	// USB_RK3399_TCPHY_H
