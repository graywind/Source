/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Mali-T860 (RK3399) P1 bring-up driver.
 *
 * The driver attaches to the device tree node, maps the GPU, CRU and PMU
 * windows, and publishes /dev/gpu/mali. It must not touch the GPU at attach:
 * the domain may be off, and a register access to an unclocked block can stall
 * the bus (the first version of this driver did exactly that and hung the
 * boot). The sequence runs only when userland writes a command to the device;
 * the text report is then returned by read(), so a shell can do:
 *
 *	echo p1 > /dev/gpu/mali
 *	cat /dev/gpu/mali
 *
 * Commands: "on" powers the domain and clocks and reads the identity;
 * "clk" reports the GPU clock from the selected PLL's registers and
 * "clk<N>" selects operating point N of the verified table;
 * "p1" additionally runs the reset, applies the revision quirks and powers the
 * units; "off" restores the CRU gate and PMU state saved before the first
 * power-up. The domain and clocks are left on after "on"/"p1" for the next
 * phase.
 *
 * Register offsets and field positions are hardware facts from ARM's Midgard
 * register map as recorded in the hardware document. Behaviour taken from the
 * GPL-2.0 panfrost driver is not copied; this driver is new MIT code.
 */

#include <new>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <bus/FDT.h>
#include <i2c.h>
#include <KernelExport.h>

#include <thermal_sensor.h>
#include <OS.h>
#include <device_manager.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include "mali_abi.h"


#define MALI_DRIVER_MODULE_NAME	"drivers/graphics/mali/driver_v1"
#define MALI_DEVICE_MODULE_NAME	"drivers/graphics/mali/device_v1"

#define MALI_GPU_REGS_SIZE		0x10000
#define MALI_CRU_BASE			0xff760000
#define MALI_PMU_BASE			0xff310000
#define MALI_AUX_REGS_SIZE		0x1000

#define MALI_GPU_ID				0x08602000

// GPU register offsets (Midgard).
#define GPU_ID					0x00
#define GPU_L2_FEATURES			0x04
#define GPU_CORE_FEATURES		0x08
#define GPU_TILER_FEATURES		0x0c
#define GPU_MEM_FEATURES		0x10
#define GPU_MMU_FEATURES		0x14
#define GPU_AS_PRESENT			0x18
#define GPU_JS_PRESENT			0x1c
#define GPU_INT_RAWSTAT			0x20
#define GPU_INT_CLEAR			0x24
#define GPU_INT_MASK			0x28
#define GPU_INT_STAT			0x2c
#define GPU_CMD					0x30
#define GPU_STATUS				0x34
#define GPU_FAULT_STATUS		0x3c
#define GPU_FAULT_ADDRESS		0x40
#define GPU_THREAD_MAX_THREADS	0xa0
#define GPU_THREAD_MAX_WORKGROUP 0xa4
#define GPU_THREAD_MAX_BARRIER	0xa8
#define GPU_THREAD_FEATURES		0xac

#define GPU_JM_CONFIG			0xf00
#define GPU_SHADER_CONFIG		0xf04
#define GPU_TILER_CONFIG		0xf08

#define GPU_CMD_SOFT_RESET		1
#define GPU_CMD_HARD_RESET		2
#define GPU_INT_RESET_COMPLETED	(1u << 8)

#define GPU_SHADER_PRESENT_L	0x100
#define GPU_SHADER_READY_L		0x140
#define GPU_SHADER_PWRON_L		0x180
#define GPU_SHADER_TRANS_L		0x200

#define GPU_TILER_PRESENT_L		0x110
#define GPU_TILER_READY_L		0x150
#define GPU_TILER_PWRON_L		0x190
#define GPU_TILER_TRANS_L		0x210

#define GPU_L2_PRESENT_L		0x120
#define GPU_L2_READY_L			0x160
#define GPU_L2_PWRON_L			0x1a0
#define GPU_L2_TRANS_L			0x220

// GPU address space registers.
#define GPU_AS(n)				(0x2400 + (n) * 0x40)
#define AS_TRANSTAB				0x00
#define AS_MEMATTR				0x08
#define AS_LOCKADDR				0x10
#define AS_COMMAND				0x18
#define AS_FAULTSTATUS			0x1c
#define AS_FAULTADDRESS			0x20
#define AS_STATUS				0x28
#define AS_TRANSCFG				0x30
#define AS_FAULTEXTRA			0x38

#define AS_COMMAND_UPDATE		1
#define AS_COMMAND_LOCK			2
#define AS_COMMAND_FLUSH_PT		4
#define AS_STATUS_ACTIVE		(1u << 0)

// Lock the whole address space (VA 0, 2 GiB) before a page-table flush. The
// region field holds log2(size) - 1; 2 GiB covers the bring-up page and the
// 512 MiB ABI window.
#define MALI_AS_LOCK_ALL		((uint64)30)

// MMU interrupt block (one bit per address space).
#define GPU_MMU_INT_RAWSTAT		0x2000
#define GPU_MMU_INT_CLEAR		0x2004
#define GPU_MMU_INT_MASK		0x2008
#define GPU_MMU_INT_STAT		0x200c

// P2 test mapping: one 4 KiB page of a 64 KiB buffer at GPU VA 0x80000.
#define MALI_BO_SIZE			(64 * 1024)
// L0, L1, L2 plus one L3 table per 2 MiB region: the bring-up region and the
// 256 regions of the 512 MiB ABI window.
#define MALI_MMU_L3_COUNT			256
#define MALI_MMU_TABLES			((3 + 1 + MALI_MMU_L3_COUNT) \
									* 512 * sizeof(uint64))
#define MALI_GPU_VA				0x00080000

// P3: one write-value job in the same page as its target word.
#define MALI_CHAIN_OFFSET		0x00
#define MALI_TARGET_OFFSET		0x100

// Job manager registers.
#define GPU_JOB_INT_RAWSTAT		0x1000
#define GPU_JOB_INT_CLEAR		0x1004
#define GPU_JOB_INT_MASK		0x1008
#define GPU_JOB_INT_STAT		0x100c
#define GPU_JOB_INT_JS_STATE	0x1010

#define GPU_JS(n)				(0x1800 + (n) * 0x80)
#define JS_HEAD					0x00
#define JS_AFFINITY				0x10
#define JS_CONFIG				0x18
#define JS_COMMAND				0x20
#define JS_STATUS				0x24
#define JS_HEAD_NEXT			0x40
#define JS_AFFINITY_NEXT		0x50
#define JS_CONFIG_NEXT			0x58
#define JS_COMMAND_NEXT			0x60

#define JS_COMMAND_START		1
#define JS_COMMAND_HARD_STOP	3
#define JS_COMMAND_NOP			0
// AS0, clean+invalidate on both ends, priority 0 (the observed Debian value).
#define JS_CONFIG_VALUE			0x00003300

// Mesa's Midgard v5 job header and write-value payload (MIT format; the kernel
// only builds a known-good chain of its own for the P3 test).
struct mali_job_header {
	uint32	exception_status;
	uint32	first_incomplete_task;
	uint64	fault_pointer;
	uint32	flags;
	uint16	dependency1;
	uint16	dependency2;
	uint64	next;
} __attribute__((packed));

#define MALI_JOB_64BIT			(1u << 0)
#define MALI_JOB_TYPE_WRITE_VALUE	(2u << 1)
#define MALI_WRITE_VALUE_ZERO	3

// Attribute set observed on Debian: index 0 non-cacheable 0x88, index 1
// cacheable 0x8d, index 2 device 0x88.
#define MALI_AS_MEMATTR			0x00888d88
#define MALI_AS_SHAREABLE		((uint64)0x2 << 8)
#define MALI_AS_ACCESS			((uint64)0x3 << 6)
#define MALI_AS_XN				((uint64)0x3 << 53)

// CRU registers (main CRU, not PMUCRU).
#define CRU_CLKSEL_CON(n)		(0x100 + (n) * 4)
#define CRU_CLKGATE_CON(n)		(0x300 + (n) * 4)

// PLL blocks inside the CRU; CON0..CON3 sit at base + 0x00..0x0c. The GPU
// mux selects among { PPLL, CPLL, GPLL, NPLL, UPLL }.
#define CRU_PLL_CPLL			0x60
#define CRU_PLL_GPLL			0x80
#define CRU_PLL_NPLL			0xa0

#define CRU_GPU_PRE_GATE		(1u << 0)		// CLKGATE_CON(13)
#define CRU_GPU_GATES			((1u << 8) | (1u << 10) | (1u << 11))
											// CLKGATE_CON(30)

// PMU power domain registers.
#define PMU_PWRDN_CON			0x14
#define PMU_PWRDN_ST			0x18
#define PMU_IDLE_REQ			0x60
#define PMU_IDLE_ST				0x64
#define PMU_PD_GPU				(1u << 15)

#define MALI_TIMEOUT			10000	// microseconds, matches the reference
#define MALI_RESET_TIMEOUT		100000

// Freed VA ranges are coalesced in this table. One entry per BO slot is enough
// for the worst-case fragmentation; if it ever fills, the range is dropped and
// the bump allocator continues (a VA leak, but only under heavy fragmentation).
#define MALI_VA_FREE_RANGES		128


struct mali_cookie {
	volatile uint32*	gpu;
	volatile uint32*	cru;
	volatile uint32*	pmu;
	area_id				gpuArea;
	area_id				cruArea;
	area_id				pmuArea;
	device_node*		node;

	// The vdd_gpu regulator (SYR828 at i2c0 0x41), resolved lazily on the
	// first clock change through the device manager.
	i2c_device_interface*	regulator;
	i2c_device		regulatorCookie;

	bool				saved;
	uint32				clksel13;
	uint32				clkgate13;
	uint32				clkgate30;
	uint32				pwrdnCon;
	uint32				idleReq;
	bool				poweredByUs;
	bool				clocksEnabledByUs;

	// Load/thermal governor (starts on the first successful power-up).
	thread_id			governorThread;
	volatile bool		governorQuit;
	bool				governorStarted;
	bigtime_t			lastSubmit;
	int32				lastGpuTemp;

	// P2: buffer object and LPAE page tables.
	area_id				boArea;
	phys_addr_t			boPhysical;
	void*				bo;
	size_t				boSize;
	area_id				tableArea;
	phys_addr_t			tablePhysical;
	uint64*				tables;
	uint64				gpuVa;
	bool				mmuReady;

	char				report[2048];
	size_t				reportLength;

	mutex				lock;
	bool				abiReady;
	bool				vmUsed;
	uint32				vmHandle;
	uint64				vmNextVa;
	struct {
		uint64	start;
		uint64	size;
	}					vaFree[MALI_VA_FREE_RANGES];
	uint32				vaFreeCount;
	bool				vaExhausted;
	bool				boExhausted;
	uint32				boCount;
};


// v0 ABI limits (minor 0.5). The ABI VAs live in a 512 MiB window aligned to
// the 2 MiB boundary above the bring-up region, so each 2 MiB range has its
// own L3 table. mesa's tiler heap is 128 MiB and its BO cache keeps one BO
// per distinct size, which sets the floor: window resizes need more than the
// original 32 slots and 256 MiB. Both values are exposed through VERSION; do
// not grow them again without an ABI minor bump.
#define MALI_MAX_BOS			1024
#define MALI_MAX_FENCES			32
#define MALI_VM_VA_BASE			0x00200000ull
#define MALI_VM_VA_SIZE			0x20000000ull
#define MALI_MAX_BO_SIZE		MALI_VM_VA_SIZE
#define MALI_MAX_VA				(MALI_VM_VA_BASE + MALI_VM_VA_SIZE)


// The bump allocator alone never reuses the window; draw workloads (a polygon
// list and descriptor pools per batch) exhaust it within a resize run. Take the
// first fitting reclaimed range, otherwise bump.
static uint64
alloc_va(mali_cookie* cookie, uint64 size)
{
	for (uint32 i = 0; i < cookie->vaFreeCount; i++) {
		if (cookie->vaFree[i].size < size)
			continue;

		const uint64 va = cookie->vaFree[i].start;
		cookie->vaFree[i].start += size;
		cookie->vaFree[i].size -= size;
		if (cookie->vaFree[i].size == 0) {
			for (uint32 j = i; j + 1 < cookie->vaFreeCount; j++)
				cookie->vaFree[j] = cookie->vaFree[j + 1];
			cookie->vaFreeCount--;
		}
		cookie->vaExhausted = false;
		return va;
	}

	const uint64 va = (cookie->vmNextVa + B_PAGE_SIZE - 1)
		& ~(uint64)(B_PAGE_SIZE - 1);
	if (va < MALI_VM_VA_BASE || va + size > MALI_VM_VA_BASE + MALI_VM_VA_SIZE
			|| va + size > MALI_MAX_VA) {
		if (!cookie->vaExhausted) {
			dprintf("mali: VA window exhausted at %#" B_PRIx64
				" (request %" B_PRIu64 ")\n", cookie->vmNextVa, size);
			cookie->vaExhausted = true;
		}
		return 0;
	}
	cookie->vmNextVa = va + size;
	cookie->vaExhausted = false;
	return va;
}


static void
free_va(mali_cookie* cookie, uint64 start, uint64 size)
{
	if (size == 0)
		return;

	uint32 i = 0;
	while (i < cookie->vaFreeCount && cookie->vaFree[i].start < start)
		i++;

	// Merge with the preceding range when adjacent.
	if (i > 0 && cookie->vaFree[i - 1].start + cookie->vaFree[i - 1].size
			== start) {
		cookie->vaFree[i - 1].size += size;
		if (i < cookie->vaFreeCount
				&& cookie->vaFree[i - 1].start + cookie->vaFree[i - 1].size
					== cookie->vaFree[i].start) {
			cookie->vaFree[i - 1].size += cookie->vaFree[i].size;
			for (uint32 j = i; j + 1 < cookie->vaFreeCount; j++)
				cookie->vaFree[j] = cookie->vaFree[j + 1];
			cookie->vaFreeCount--;
		}
		return;
	}

	// Merge with the following range when adjacent.
	if (i < cookie->vaFreeCount && start + size == cookie->vaFree[i].start) {
		cookie->vaFree[i].start = start;
		cookie->vaFree[i].size += size;
		return;
	}

	if (cookie->vaFreeCount >= MALI_VA_FREE_RANGES)
		return;	// drop the range; the bump allocator continues

	for (uint32 j = cookie->vaFreeCount; j > i; j--)
		cookie->vaFree[j] = cookie->vaFree[j - 1];
	cookie->vaFree[i].start = start;
	cookie->vaFree[i].size = size;
	cookie->vaFreeCount++;
}


struct mali_bo {
	bool		used;
	uint32		handle;
	area_id		area;
	area_id		mapArea;
	void*		cpu;
	phys_addr_t* pages;
	uint32		pageCount;
	uint64		size;
	uint64		gpuVa;
	uint32		flags;
	bool		mapped;
};


struct mali_fence {
	bool		used;
	uint32		handle;
	bool		signalled;
	status_t	status;
};


struct mali_client {
	mali_cookie*	driver;
	mali_bo			bos[MALI_MAX_BOS];
	mali_fence		fences[MALI_MAX_FENCES];
	uint32			nextBoHandle;
	uint32			nextFenceHandle;
	uint32			faultScans;
	uint32			faultDumps;
	uint64			lastTilerChain;
};


static device_manager_info* sDeviceManager;


static inline uint32
reg_read(volatile uint32* regs, uint32 offset)
{
	return regs[offset / 4];
}


static inline void
reg_write(volatile uint32* regs, uint32 offset, uint32 value)
{
	regs[offset / 4] = value;
}


static bool
wait_for(volatile uint32* regs, uint32 offset, uint32 mask, uint32 value,
	bigtime_t timeout)
{
	bigtime_t deadline = system_time() + timeout;
	for (;;) {
		if ((reg_read(regs, offset) & mask) == value)
			return true;
		if (system_time() >= deadline)
			return false;
		snooze(100);
	}
}


static inline void
reg_write64(volatile uint32* regs, uint32 offset, uint64 value)
{
	reg_write(regs, offset, (uint32)value);
	reg_write(regs, offset + 4, (uint32)(value >> 32));
}


static inline uint64
reg_read64(volatile uint32* regs, uint32 offset)
{
	return (uint64)reg_read(regs, offset)
		| ((uint64)reg_read(regs, offset + 4) << 32);
}


// The GPU is not coherent with the CPU. Mali's "non-cacheable" attribute is an
// implementation-defined policy, so clean and invalidate the CPU's lines
// explicitly around every GPU access to a shared buffer.
static void
cache_clean_invalidate(void* address, size_t size)
{
#if defined(__aarch64__)
	uint64 ctr;
	__asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr));
	const addr_t line = 4 << ((ctr >> 16) & 0xf);
	const addr_t start = (addr_t)address & ~(line - 1);
	const addr_t end = (addr_t)address + size;
	for (addr_t p = start; p < end; p += line)
		__asm__ __volatile__("dc civac, %0" : : "r"(p) : "memory");
	__asm__ __volatile__("dsb sy" : : : "memory");
#else
	(void)address;
	(void)size;
#endif
}


// Clean by VA to the point of coherency: the CPU wrote, the GPU will read.
static void
cache_clean(void* address, size_t size)
{
#if defined(__aarch64__)
	uint64 ctr;
	__asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr));
	const addr_t line = 4 << ((ctr >> 16) & 0xf);
	const addr_t start = (addr_t)address & ~(line - 1);
	const addr_t end = (addr_t)address + size;
	for (addr_t p = start; p < end; p += line)
		__asm__ __volatile__("dc cvac, %0" : : "r"(p) : "memory");
	__asm__ __volatile__("dsb sy" : : : "memory");
#else
	(void)address;
	(void)size;
#endif
}


// Invalidate by VA to the point of coherency: the GPU wrote, the CPU will read.
static void
cache_invalidate(void* address, size_t size)
{
#if defined(__aarch64__)
	uint64 ctr;
	__asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr));
	const addr_t line = 4 << ((ctr >> 16) & 0xf);
	const addr_t start = (addr_t)address & ~(line - 1);
	const addr_t end = (addr_t)address + size;
	for (addr_t p = start; p < end; p += line)
		__asm__ __volatile__("dc ivac, %0" : : "r"(p) : "memory");
	__asm__ __volatile__("dsb sy" : : : "memory");
#else
	(void)address;
	(void)size;
#endif
}


static void
say(mali_cookie* cookie, const char* format, ...)
{
	if (cookie->reportLength >= sizeof(cookie->report) - 1)
		return;

	va_list args;
	va_start(args, format);
	size_t space = (sizeof(cookie->report) - 1) - cookie->reportLength;
	int length = vsnprintf(cookie->report + cookie->reportLength, space + 1,
		format, args);
	va_end(args);

	if (length < 0)
		return;
	if ((size_t)length > space)
		length = space;
	cookie->reportLength += length;
}


static fdt_device_module_info*
get_fdt(device_node* node, fdt_device** _device)
{
	fdt_device_module_info* module;
	if (sDeviceManager->get_driver(node, (driver_module_info**)&module,
			(void**)_device) != B_OK)
		return NULL;
	return module;
}


static bool
is_compatible(device_node* node)
{
	fdt_device* device;
	fdt_device_module_info* module = get_fdt(node, &device);
	if (module == NULL)
		return false;

	int length = 0;
	const char* compatible
		= (const char*)module->get_prop(device, "compatible", &length);
	if (compatible == NULL)
		return false;

	for (int offset = 0; offset < length;
			offset += (int)strlen(compatible + offset) + 1) {
		if (strcmp(compatible + offset, "arm,mali-t860") == 0
			|| strcmp(compatible + offset, "arm,mali-midgard") == 0)
			return true;
	}
	return false;
}


// Remember the state we are about to change, so "off" can put it back.
static void
save_state(mali_cookie* cookie)
{
	if (cookie->saved)
		return;

	cookie->clksel13 = reg_read(cookie->cru, CRU_CLKSEL_CON(13));
	cookie->clkgate13 = reg_read(cookie->cru, CRU_CLKGATE_CON(13));
	cookie->clkgate30 = reg_read(cookie->cru, CRU_CLKGATE_CON(30));
	cookie->pwrdnCon = reg_read(cookie->pmu, PMU_PWRDN_CON);
	cookie->idleReq = reg_read(cookie->pmu, PMU_IDLE_REQ);
	cookie->saved = true;
}


static void
set_gpu_clock(mali_cookie* cookie, uint32 mux, uint32 divider)
{
	// bits 7:5 select the parent, bits 4:0 are divider - 1
	uint32 value = (mux << 5) | (divider - 1);
	reg_write(cookie->cru, CRU_CLKSEL_CON(13), value | (0xffu << 16));
	snooze(1000);
}


// Candidate operating points. The rate is not implied by the parent name:
// the firmware programs CPLL for its own needs (384 MHz on this board, not
// the 800 MHz a running Linux later uses), so every rate is computed from
// the PLL's own registers at selection time. The required voltage comes from
// the SoC's GPU OPP table: 825 mV up to 400 MHz, 875 mV at 500, 925 mV at
// 594 and 1100 mV at 800; the driver raises the voltage before raising the
// clock and lowers it only after the clock is down.
static const struct gpu_opp {
	uint32		mux;
	uint32		divider;
} kGpuOpps[] = {
	{ 2, 3 },	// GPLL/3 = 198 MHz
	{ 2, 2 },	// GPLL/2 = 297 MHz (default)
	{ 1, 2 },	// CPLL/2 (firmware-dependent)
	{ 3, 2 },	// NPLL/2 (firmware-dependent)
	{ 2, 1 },	// GPLL/1 = 594 MHz
};
#define kGpuDefaultOpp 1
#define kGpuOppCount (sizeof(kGpuOpps) / sizeof(kGpuOpps[0]))

#define kGpuSafeMinHz	100000000ull
#define kGpuSafeMaxHz	800000000ull

#define SYR828_REG_VSEL0	0x00
#define SYR828_NSEL_MASK	0x3f
#define SYR828_VOLTAGE_BASE	712500
#define SYR828_VOLTAGE_STEP	12500


static uint64
gpu_clock_rate(mali_cookie* cookie, uint32 mux, uint32 divider);


// The PLL output rate from its CON0..CON3 registers: integer mode uses
// fref/refdiv*fbdiv, fractional mode adds fref*fracdiv >> 24; postdiv1 and
// postdiv2 divide the VCO. Facts from NetBSD's rk3399_cru.c (BSD-2).
static uint64
gpu_pll_rate(mali_cookie* cookie, uint32 base)
{
	const uint32 con0 = reg_read(cookie->cru, base + 0x00);
	const uint32 con1 = reg_read(cookie->cru, base + 0x04);
	const uint32 con2 = reg_read(cookie->cru, base + 0x08);
	const uint32 con3 = reg_read(cookie->cru, base + 0x0c);

	const uint32 fbdiv = con0 & 0xfff;
	const uint32 postdiv1 = (con1 >> 8) & 0x7;
	const uint32 postdiv2 = (con1 >> 12) & 0x7;
	const uint32 refdiv = con1 & 0x3f;
	const uint32 fracdiv = con2 & 0xffffff;
	if (fbdiv == 0 || refdiv == 0 || postdiv1 == 0 || postdiv2 == 0)
		return 0;

	uint64 vco = (uint64)(24000000 / refdiv) * fbdiv;
	if ((con3 & (1u << 3)) == 0)	// fractional mode
		vco += ((uint64)24000000 * fracdiv) >> 24;
	return vco / postdiv1 / postdiv2;
}


// Find the i2c device node of the GPU regulator by depth-limited traversal
// from the device manager root; the syr828 node lives under the i2c0
// controller, several levels down.
static device_node*
find_regulator_node(device_node* parent, int depth)
{
	if (depth <= 0)
		return NULL;

	device_attr attrs[] = {
		{ B_DEVICE_BUS, B_STRING_TYPE, { .string = "i2c" }},
		{ ACPI_DEVICE_HID_ITEM, B_STRING_TYPE,
			{ .string = "silergy,syr828" }},
		{ NULL }
	};
	device_node* match = NULL;
	if (sDeviceManager->get_next_child_node(parent, attrs, &match) == B_OK)
		return match;

	device_attr anyAttrs[] = { { NULL } };
	device_node* child = NULL;
	while (sDeviceManager->get_next_child_node(parent, anyAttrs, &child)
			== B_OK) {
		device_node* found = find_regulator_node(child, depth - 1);
		if (found != NULL) {
			sDeviceManager->put_node(child);
			return found;
		}
	}
	return NULL;
}


static status_t
syr828_read8(mali_cookie* cookie, uint8 reg, uint8* value)
{
	status_t status = cookie->regulator->acquire_bus(cookie->regulatorCookie);
	if (status != B_OK)
		return status;
	status = cookie->regulator->exec_command(cookie->regulatorCookie,
		I2C_OP_READ_STOP, &reg, 1, value, 1);
	cookie->regulator->release_bus(cookie->regulatorCookie);
	return status;
}


static status_t
gpu_voltage_read(mali_cookie* cookie, int32* microvolts)
{
	if (cookie->regulator == NULL) {
		device_node* root = sDeviceManager->get_root_node();
		device_node* node = root != NULL
			? find_regulator_node(root, 8) : NULL;
		if (root != NULL)
			sDeviceManager->put_node(root);
		if (node == NULL)
			return B_ENTRY_NOT_FOUND;
		status_t status = sDeviceManager->get_driver(node,
			(driver_module_info**)&cookie->regulator,
			(void**)&cookie->regulatorCookie);
		sDeviceManager->put_node(node);
		if (status != B_OK || cookie->regulator == NULL) {
			cookie->regulator = NULL;
			return status != B_OK ? status : B_ERROR;
		}
	}

	uint8 value;
	status_t status = syr828_read8(cookie, SYR828_REG_VSEL0, &value);
	if (status != B_OK)
		return status;
	*microvolts = SYR828_VOLTAGE_BASE
		+ (value & SYR828_NSEL_MASK) * SYR828_VOLTAGE_STEP;
	return B_OK;
}


static status_t
gpu_voltage_set(mali_cookie* cookie, int32 microvolts)
{
	uint8 value;
	status_t status = syr828_read8(cookie, SYR828_REG_VSEL0, &value);
	if (status != B_OK)
		return status;

	const uint32 nsel = (microvolts - SYR828_VOLTAGE_BASE)
		/ SYR828_VOLTAGE_STEP;
	uint8 command[2] = { SYR828_REG_VSEL0,
		(uint8)((value & ~SYR828_NSEL_MASK) | nsel) };
	status = cookie->regulator->acquire_bus(cookie->regulatorCookie);
	if (status != B_OK)
		return status;
	status = cookie->regulator->exec_command(cookie->regulatorCookie,
		I2C_OP_WRITE_STOP, command, sizeof(command), NULL, 0);
	cookie->regulator->release_bus(cookie->regulatorCookie);
	if (status != B_OK)
		return status;

	int32 readback;
	status = gpu_voltage_read(cookie, &readback);
	if (status != B_OK)
		return status;
	return readback == SYR828_VOLTAGE_BASE + (int32)nsel * SYR828_VOLTAGE_STEP
		? B_OK : B_ERROR;
}


// The SoC's GPU OPP voltage for a rate; -1 above the table's top.
static int32
voltage_for_rate(uint64 hz)
{
	if (hz <= 400000000ull)
		return 825000;
	if (hz <= 500000000ull)
		return 875000;
	if (hz <= 594000000ull)
		return 925000;
	if (hz <= 800000000ull)
		return 1100000;
	return -1;
}


// Report the parent, divider and rate the GPU clock is actually programmed
// to, computed from the selected PLL's own registers rather than assumed.
static void
report_gpu_clock(mali_cookie* cookie)
{
	const uint32 value = reg_read(cookie->cru, CRU_CLKSEL_CON(13));
	const uint32 mux = (value >> 5) & 0x7;
	const uint32 divider = (value & 0x1f) + 1;
	static const struct { uint32 base; const char* name; } parents[] = {
		{ 0, "PPLL" }, { CRU_PLL_CPLL, "CPLL" }, { CRU_PLL_GPLL, "GPLL" },
		{ CRU_PLL_NPLL, "NPLL" }, { 0, "UPLL" }
	};
	const char* name = mux < 5 ? parents[mux].name : "?";
	uint64 pll = 0;
	if (mux == 1)
		pll = gpu_pll_rate(cookie, CRU_PLL_CPLL);
	else if (mux == 2)
		pll = gpu_pll_rate(cookie, CRU_PLL_GPLL);
	else if (mux == 3)
		pll = gpu_pll_rate(cookie, CRU_PLL_NPLL);

	int32 microvolts = 0;
	gpu_voltage_read(cookie, &microvolts);
	say(cookie, "clock: %s/%u = %" B_PRIu64 " MHz, vdd_gpu %"
		B_PRId32 " uV (CLKSEL_CON(13) %#08" B_PRIx32 ")\n", name, divider,
		pll / divider / 1000000, microvolts, value);
}


static uint64
gpu_clock_rate(mali_cookie* cookie, uint32 mux, uint32 divider)
{
	const uint32 base = mux == 1 ? CRU_PLL_CPLL
		: mux == 2 ? CRU_PLL_GPLL
		: mux == 3 ? CRU_PLL_NPLL : 0;
	if (base == 0)
		return 0;
	return gpu_pll_rate(cookie, base) / divider;
}


static bool
select_gpu_opp(mali_cookie* cookie, uint32 index)
{
	if (index >= kGpuOppCount) {
		say(cookie, "clock: no operating point %" B_PRIu32 "\n", index);
		return false;
	}

	const gpu_opp& opp = kGpuOpps[index];
	const uint64 rate = gpu_clock_rate(cookie, opp.mux, opp.divider);
	if (rate < kGpuSafeMinHz || rate > kGpuSafeMaxHz) {
		say(cookie, "clock: point %" B_PRIu32 " is %" B_PRIu64 " MHz,"
			" outside the %" B_PRIu64 "-%s MHz band\n", index,
			rate / 1000000, kGpuSafeMinHz / 1000000,
			"800");
		return false;
	}

	const int32 needed = voltage_for_rate(rate);
	if (needed < 0) {
		say(cookie, "clock: no OPP voltage for %" B_PRIu64 " MHz\n",
			rate / 1000000);
		return false;
	}

	int32 currentVoltage = 0;
	status_t voltageStatus = gpu_voltage_read(cookie, &currentVoltage);
	if (voltageStatus != B_OK && needed > 825000) {
		say(cookie, "clock: no regulator access (%s), refusing %"
			B_PRIu64 " MHz\n", strerror(voltageStatus), rate / 1000000);
		return false;
	}

	const uint32 value = reg_read(cookie->cru, CRU_CLKSEL_CON(13));
	const uint64 currentRate = gpu_clock_rate(cookie, (value >> 5) & 0x7,
		(value & 0x1f) + 1);

	// Raising: voltage first, then the clock. Lowering: clock first, then
	// the voltage (a raise at the old voltage can be unstable; a voltage
	// drop before the clock can brown out the GPU).
	if (rate > currentRate && voltageStatus == B_OK
			&& currentVoltage < needed) {
		status_t status = gpu_voltage_set(cookie, needed);
		if (status != B_OK) {
			say(cookie, "clock: raising vdd_gpu to %" B_PRId32
				" uV failed: %s\n", needed, strerror(status));
			return false;
		}
	}

	set_gpu_clock(cookie, opp.mux, opp.divider);

	if (rate <= currentRate && voltageStatus == B_OK
			&& currentVoltage > needed) {
		status_t status = gpu_voltage_set(cookie, needed);
		if (status != B_OK)
			say(cookie, "clock: lowering vdd_gpu to %" B_PRId32
				" uV failed: %s\n", needed, strerror(status));
	}

	say(cookie, "clock: %" B_PRIu64 " MHz selected (mux %" B_PRIu32
		" div %" B_PRIu32 ", vdd_gpu %" B_PRId32 " uV, GPU_ID %#08"
		B_PRIx32 ")\n", rate / 1000000, opp.mux, opp.divider,
		needed, reg_read(cookie->gpu, GPU_ID));
	return reg_read(cookie->gpu, GPU_ID) == MALI_GPU_ID;
}


static void
start_governor(mali_cookie* cookie);


// The clock and the domain have to be up before any GPU register is touched;
// register accesses to an unclocked block can stall the bus.
static bool
power_on(mali_cookie* cookie)
{
	save_state(cookie);

	// ACLK_GPU_PRE, ACLK_GPU and the performance/GRF gates.
	reg_write(cookie->cru, CRU_CLKGATE_CON(13),
		(uint32)CRU_GPU_PRE_GATE << 16);
	reg_write(cookie->cru, CRU_CLKGATE_CON(30),
		(uint32)CRU_GPU_GATES << 16);
	cookie->clocksEnabledByUs = true;

	say(cookie, "clock: CLKSEL_CON(13) %#08" B_PRIx32
		" CLKGATE_CON(13) %#08" B_PRIx32 " CLKGATE_CON(30) %#08"
		B_PRIx32 "\n",
		reg_read(cookie->cru, CRU_CLKSEL_CON(13)),
		reg_read(cookie->cru, CRU_CLKGATE_CON(13)),
		reg_read(cookie->cru, CRU_CLKGATE_CON(30)));

	// The firmware leaves aclk_gpu_pre muxed to the NPLL, which it has not
	// brought up as the GPU clock, so the GPU runs at a reference-slow rate.
	// Select the default operating point (GPLL/2 = 297 MHz) instead: the
	// GPLL is always programmed, and 297 MHz is an operating point the
	// default GPU voltage supports.
	//
	// Register facts: CLKSEL_CON(13) holds the mux in bits [7:5] with the
	// parents { PPLL, CPLL, GPLL, NPLL } and the divider in bits [4:0]
	// (divider = field + 1); CRU writes use the high 16 bits as the write
	// mask. Verified against NetBSD's rk3399_cru.c (BSD-2) and the Linux
	// clk-rk3399/clk-pll encodings ([GPL] behaviour facts, no code copied).
	select_gpu_opp(cookie, kGpuDefaultOpp);

	bool wasOff = (reg_read(cookie->pmu, PMU_PWRDN_ST) & PMU_PD_GPU) != 0;
	say(cookie, "PMU: PWRDN_ST %#08" B_PRIx32 " (%s)\n",
		reg_read(cookie->pmu, PMU_PWRDN_ST), wasOff ? "off" : "on");

	if (wasOff) {
		reg_write(cookie->pmu, PMU_PWRDN_CON, 1u << (15 + 16));
		bool up = wait_for(cookie->pmu, PMU_PWRDN_ST, PMU_PD_GPU, 0,
			MALI_TIMEOUT);
		reg_write(cookie->pmu, PMU_IDLE_REQ, 1u << 16);
		say(cookie, "PMU: power-up %s (PWRDN_ST %#08" B_PRIx32 ")\n",
			up ? "ok" : "TIMEOUT", reg_read(cookie->pmu, PMU_PWRDN_ST));
		cookie->poweredByUs = up;
		if (!up)
			return false;
	}

	// Give the domain time to settle before the first register access.
	snooze(1000);
	start_governor(cookie);
	return true;
}


static bool
identify(mali_cookie* cookie)
{
	say(cookie, "GPU_ID %#08" B_PRIx32 "\n",
		reg_read(cookie->gpu, GPU_ID));

	if (reg_read(cookie->gpu, GPU_ID) != MALI_GPU_ID) {
		// The firmware may have left ACLK_GPU_PRE on a stopped parent.
		static const struct { uint32 mux; const char* name; } candidates[] = {
			{ 2, "GPLL/2" }, { 1, "CPLL/2" }, { 3, "NPLL/2" }
		};
		for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]);
				i++) {
			set_gpu_clock(cookie, candidates[i].mux, 2);
			say(cookie, "clock fallback %s -> GPU_ID %#08" B_PRIx32 "\n",
				candidates[i].name, reg_read(cookie->gpu, GPU_ID));
			if (reg_read(cookie->gpu, GPU_ID) == MALI_GPU_ID)
				break;
		}
	}

	say(cookie, "features: L2 %#08" B_PRIx32 " core %#08" B_PRIx32
		" tiler %#08" B_PRIx32 " mem %#08" B_PRIx32 " mmu %#08" B_PRIx32
		" as %#08" B_PRIx32 " js %#08" B_PRIx32 "\n",
		reg_read(cookie->gpu, GPU_L2_FEATURES),
		reg_read(cookie->gpu, GPU_CORE_FEATURES),
		reg_read(cookie->gpu, GPU_TILER_FEATURES),
		reg_read(cookie->gpu, GPU_MEM_FEATURES),
		reg_read(cookie->gpu, GPU_MMU_FEATURES),
		reg_read(cookie->gpu, GPU_AS_PRESENT),
		reg_read(cookie->gpu, GPU_JS_PRESENT));
	say(cookie, "threads: max %#08" B_PRIx32 " workgroup %#08" B_PRIx32
		" barrier %#08" B_PRIx32 " features %#08" B_PRIx32 "\n",
		reg_read(cookie->gpu, GPU_THREAD_MAX_THREADS),
		reg_read(cookie->gpu, GPU_THREAD_MAX_WORKGROUP),
		reg_read(cookie->gpu, GPU_THREAD_MAX_BARRIER),
		reg_read(cookie->gpu, GPU_THREAD_FEATURES));

	return reg_read(cookie->gpu, GPU_ID) == MALI_GPU_ID;
}


static bool
soft_reset(mali_cookie* cookie)
{
	// Clear a stale completion bit first so the poll cannot see it.
	reg_write(cookie->gpu, GPU_INT_MASK, 0);
	reg_write(cookie->gpu, GPU_INT_CLEAR, 0xffffffff);
	reg_write(cookie->gpu, GPU_INT_CLEAR, GPU_INT_RESET_COMPLETED);

	reg_write(cookie->gpu, GPU_CMD, GPU_CMD_SOFT_RESET);
	bool done = wait_for(cookie->gpu, GPU_INT_RAWSTAT,
		GPU_INT_RESET_COMPLETED, GPU_INT_RESET_COMPLETED,
		MALI_RESET_TIMEOUT);
	say(cookie, "reset: soft %s (rawstat %#08" B_PRIx32 " status %#08"
		B_PRIx32 ")\n", done ? "ok" : "TIMEOUT",
		reg_read(cookie->gpu, GPU_INT_RAWSTAT),
		reg_read(cookie->gpu, GPU_STATUS));

	if (!done) {
		reg_write(cookie->gpu, GPU_CMD, GPU_CMD_HARD_RESET);
		done = wait_for(cookie->gpu, GPU_INT_RAWSTAT,
			GPU_INT_RESET_COMPLETED, GPU_INT_RESET_COMPLETED, 1000 * 1000);
		say(cookie, "reset: hard %s (rawstat %#08" B_PRIx32 ")\n",
			done ? "ok" : "TIMEOUT",
			reg_read(cookie->gpu, GPU_INT_RAWSTAT));
	}

	if (done)
		reg_write(cookie->gpu, GPU_INT_CLEAR, GPU_INT_RESET_COMPLETED);
	return done;
}


static void
configure(mali_cookie* cookie)
{
	uint32 id = reg_read(cookie->gpu, GPU_ID);
	if ((id & 0xffff) >= 0x2000) {
		// T860 revision 0x2000: maximum job-throttle limit in bits 8:3.
		uint32 config = reg_read(cookie->gpu, GPU_JM_CONFIG);
		config = (config & ~(0x3fu << 3)) | (0x3fu << 3);
		reg_write(cookie->gpu, GPU_JM_CONFIG, config);
		say(cookie, "config: JM_CONFIG %#08" B_PRIx32 "\n",
			reg_read(cookie->gpu, GPU_JM_CONFIG));
	}

	reg_write(cookie->gpu, GPU_SHADER_CONFIG,
		reg_read(cookie->gpu, GPU_SHADER_CONFIG) | (1u << 16));
	reg_write(cookie->gpu, GPU_TILER_CONFIG,
		reg_read(cookie->gpu, GPU_TILER_CONFIG) | 1u);
	say(cookie, "config: SHADER_CONFIG %#08" B_PRIx32 " TILER_CONFIG %#08"
		B_PRIx32 "\n", reg_read(cookie->gpu, GPU_SHADER_CONFIG),
		reg_read(cookie->gpu, GPU_TILER_CONFIG));
}


static bool
power_units(mali_cookie* cookie)
{
	uint32 shader = reg_read(cookie->gpu, GPU_SHADER_PRESENT_L);
	uint32 tiler = reg_read(cookie->gpu, GPU_TILER_PRESENT_L);
	uint32 l2 = reg_read(cookie->gpu, GPU_L2_PRESENT_L);
	say(cookie, "units: present shader %#08" B_PRIx32 " tiler %#08" B_PRIx32
		" l2 %#08" B_PRIx32 "\n", shader, tiler, l2);

	reg_write(cookie->gpu, GPU_L2_PWRON_L, l2);
	reg_write(cookie->gpu, GPU_SHADER_PWRON_L, shader);
	reg_write(cookie->gpu, GPU_TILER_PWRON_L, tiler);

	bool up = wait_for(cookie->gpu, GPU_L2_TRANS_L, l2, 0, MALI_TIMEOUT)
		&& wait_for(cookie->gpu, GPU_SHADER_TRANS_L, shader, 0, MALI_TIMEOUT)
		&& wait_for(cookie->gpu, GPU_TILER_TRANS_L, tiler, 0, MALI_TIMEOUT);
	say(cookie, "units: power-on %s; ready shader %#08" B_PRIx32
		" tiler %#08" B_PRIx32 " l2 %#08" B_PRIx32 "\n", up ? "ok" : "TIMEOUT",
		reg_read(cookie->gpu, GPU_SHADER_READY_L),
		reg_read(cookie->gpu, GPU_TILER_READY_L),
		reg_read(cookie->gpu, GPU_L2_READY_L));
	return up;
}


static bool
wait_as_idle(mali_cookie* cookie, uint32 as, bigtime_t timeout)
{
	bigtime_t deadline = system_time() + timeout;
	while ((reg_read(cookie->gpu, GPU_AS(as) + AS_STATUS) & AS_STATUS_ACTIVE)
			!= 0) {
		if (system_time() >= deadline)
			return false;
		snooze(100);
	}
	return true;
}


// Re-apply the address-space registers from the existing page tables. Used at
// bring-up and again after an engine reset; the tables stay in memory.
static bool
program_as(mali_cookie* cookie)
{
	const uint32 base = GPU_AS(0);
	if (!wait_as_idle(cookie, 0, 100 * 1000))
		return false;

	reg_write64(cookie->gpu, base + AS_TRANSTAB, cookie->tablePhysical | 0x3);
	reg_write64(cookie->gpu, base + AS_MEMATTR, MALI_AS_MEMATTR);
	reg_write64(cookie->gpu, base + AS_TRANSCFG, 0);
	reg_write(cookie->gpu, base + AS_COMMAND, AS_COMMAND_UPDATE);
	return wait_as_idle(cookie, 0, 100 * 1000);
}


static int32
governor_thread(void* data)
{
	mali_cookie* cookie = (mali_cookie*)data;

	thermal_sensor_module_info* sensor = NULL;
	if (get_module(THERMAL_SENSOR_MODULE_NAME, (module_info**)&sensor)
			!= B_OK) {
		sensor = NULL;
		dprintf("mali: governor: no thermal sensor module, staying out"
			" of the way\n");
	}

	// The ladder in increasing rate: GPLL/3 (198), GPLL/2 (297),
	// NPLL/2 (500) and GPLL/1 (594).
	static const uint32 ladder[] = { 0, 1, 3, 4 };
	const uint32 ladderCount = sizeof(ladder) / sizeof(ladder[0]);

	while (!cookie->governorQuit) {
		snooze(1000000);
		if (cookie->governorQuit || sensor == NULL)
			continue;

		int32 gpuTemp;
		if (sensor->get_temperature(THERMAL_CHANNEL_GPU, &gpuTemp) != B_OK)
			continue;
		cookie->lastGpuTemp = gpuTemp;

		// Never touch the clock while the domain is off.
		if ((reg_read(cookie->pmu, PMU_PWRDN_ST) & PMU_PD_GPU) != 0)
			continue;

		// The current position is the highest ladder point at or below the
		// programmed rate; a manual CPLL point sits between two steps and
		// is pulled onto the ladder by the next decision.
		const uint32 value = reg_read(cookie->cru, CRU_CLKSEL_CON(13));
		const uint64 rate = gpu_clock_rate(cookie, (value >> 5) & 0x7,
			(value & 0x1f) + 1);
		uint32 position = 0;
		for (uint32 i = 0; i < ladderCount; i++) {
			const gpu_opp& opp = kGpuOpps[ladder[i]];
			if (gpu_clock_rate(cookie, opp.mux, opp.divider) <= rate)
				position = i;
		}

		// Thermal caps: 75 C caps at 297 MHz, 85 C at 198 MHz; the TSADC
		// shutdown limit (95 C) is the hardware's own.
		const uint32 maxPosition = gpuTemp >= 85000 ? 0
			: gpuTemp >= 75000 ? 1 : ladderCount - 1;
		const bigtime_t idle = system_time() - cookie->lastSubmit;
		uint32 desired = position;
		if (position > maxPosition)
			desired = maxPosition;
		else if (idle < 2000000 && position < maxPosition)
			desired = position + 1;
		else if (idle > 5000000 && position > 0)
			desired = position - 1;

		if (desired == position)
			continue;

		// Only change an idle GPU; a busy one is retried next second.
		if (!wait_as_idle(cookie, 0, 100 * 1000))
			continue;

		mutex_lock(&cookie->lock);
		select_gpu_opp(cookie, ladder[desired]);
		mutex_unlock(&cookie->lock);
	}

	if (sensor != NULL)
		put_module(THERMAL_SENSOR_MODULE_NAME);
	return 0;
}


static void
start_governor(mali_cookie* cookie)
{
	if (cookie->governorStarted)
		return;
	cookie->governorStarted = true;

	cookie->governorThread = spawn_kernel_thread(governor_thread,
		"mali governor", B_LOW_PRIORITY, cookie);
	if (cookie->governorThread >= B_OK)
		resume_thread(cookie->governorThread);
	else
		dprintf("mali: governor thread failed to start (%s)\n",
			strerror(cookie->governorThread));
}


// Allocate the P2 buffer object and its page-table pages once. The BO is a
// physically contiguous kernel area; userland mapping is the next increment.
static bool
allocate_buffers(mali_cookie* cookie)
{
	if (cookie->boArea < B_OK) {
		void* address;
		cookie->boArea = create_area("mali bo", &address,
			B_ANY_KERNEL_ADDRESS, MALI_BO_SIZE, B_32_BIT_CONTIGUOUS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		if (cookie->boArea < B_OK) {
			say(cookie, "mmu: BO allocation failed: %s\n",
				strerror(cookie->boArea));
			return false;
		}

		physical_entry entry;
		if (get_memory_map(address, MALI_BO_SIZE, &entry, 1) < B_OK) {
			say(cookie, "mmu: cannot get the BO physical address\n");
			return false;
		}

		cookie->bo = address;
		cookie->boPhysical = entry.address;
		cookie->boSize = MALI_BO_SIZE;
		for (size_t i = 0; i < cookie->boSize; i++)
			((uint8*)cookie->bo)[i] = (uint8)(i * 7 + 3);
	}

	if (cookie->tableArea < B_OK) {
		void* address;
		cookie->tableArea = create_area("mali mmu tables", &address,
			B_ANY_KERNEL_ADDRESS, MALI_MMU_TABLES, B_32_BIT_CONTIGUOUS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		if (cookie->tableArea < B_OK) {
			say(cookie, "mmu: table allocation failed: %s\n",
				strerror(cookie->tableArea));
			return false;
		}

		physical_entry entry;
		if (get_memory_map(address, MALI_MMU_TABLES, &entry, 1) < B_OK) {
			say(cookie, "mmu: cannot get the table physical address\n");
			return false;
		}

		cookie->tables = (uint64*)address;
		cookie->tablePhysical = entry.address;
	}

	return true;
}


// Return the L3 table that covers a GPU VA in the AS0 page tables. Table 3
// covers the bring-up region (L2 index 0); the ABI window uses one table per
// 2 MiB region after it.
static uint64*
l3_for_va(mali_cookie* cookie, uint64 va)
{
	const uint32 i2 = (va >> 21) & 0x1ff;
	if (i2 > MALI_MMU_L3_COUNT)
		return NULL;
	return cookie->tables + (3 + i2) * 512;
}


// Build a four-level LPAE walk and map the first BO page at MALI_GPU_VA. The
// Mali final descriptor uses the block type even at the 4 KiB level, has no
// ARM access flag, and takes its attribute index from AS_MEMATTR.
static bool
setup_mmu(mali_cookie* cookie)
{
	if (!allocate_buffers(cookie))
		return false;

	const uint64 va = MALI_GPU_VA;
	const uint32 i0 = (va >> 39) & 0x1ff;
	const uint32 i1 = (va >> 30) & 0x1ff;
	const uint32 i3 = (va >> 12) & 0x1ff;

	uint64* l0 = cookie->tables;
	uint64* l1 = l0 + 512;
	uint64* l2 = l1 + 512;

	memset(cookie->tables, 0, MALI_MMU_TABLES);
	l0[i0] = (cookie->tablePhysical + 512 * sizeof(uint64)) | 0x3;
	l1[i1] = (cookie->tablePhysical + 1024 * sizeof(uint64)) | 0x3;

	// One L3 table for the bring-up region and one per ABI 2 MiB region.
	for (uint32 i2 = 0; i2 <= MALI_MMU_L3_COUNT; i2++) {
		l2[i2] = (cookie->tablePhysical
			+ (uint64)(3 + i2) * 512 * sizeof(uint64)) | 0x3;
	}

	uint64* l3 = l3_for_va(cookie, va);
	l3[i3] = (cookie->boPhysical & ~(uint64)(B_PAGE_SIZE - 1))
		| MALI_AS_XN | MALI_AS_SHAREABLE | MALI_AS_ACCESS | 0x1;

	cache_clean_invalidate(cookie->tables, MALI_MMU_TABLES);
	cache_clean_invalidate(cookie->bo, cookie->boSize);

	const uint32 as = 0;
	const uint32 base = GPU_AS(as);
	const bool updated = program_as(cookie);
	if (!updated)
		say(cookie, "mmu: AS%" B_PRIu32 " update failed\n", as);

	say(cookie, "mmu: BO %" B_PRIuSIZE " bytes phys %#" B_PRIxPHYSADDR
		" gpu %#" B_PRIx64 "\n", cookie->boSize, cookie->boPhysical, va);
	say(cookie, "mmu: tables phys %#" B_PRIxPHYSADDR " L0[%" B_PRIu32
		"] %#" B_PRIx64 " L1[%" B_PRIu32 "] %#" B_PRIx64 " L2[%"
		B_PRIu32 "] %#" B_PRIx64 " L3[%" B_PRIu32 "] %#" B_PRIx64 "\n",
		cookie->tablePhysical, i0, l0[i0], i1, l1[i1],
		(uint32)((va >> 21) & 0x1ff), l2[(va >> 21) & 0x1ff], i3, l3[i3]);
	say(cookie, "mmu: AS%" B_PRIu32 " TRANSTAB %#" B_PRIx64 " MEMATTR %#"
		B_PRIx64 " TRANSCFG %#" B_PRIx64 " STATUS %#08" B_PRIx32
		" FAULTSTATUS %#08" B_PRIx32 " update %s\n", as,
		reg_read64(cookie->gpu, base + AS_TRANSTAB),
		reg_read64(cookie->gpu, base + AS_MEMATTR),
		reg_read64(cookie->gpu, base + AS_TRANSCFG),
		reg_read(cookie->gpu, base + AS_STATUS),
		reg_read(cookie->gpu, base + AS_FAULTSTATUS),
		updated ? "ok" : "TIMEOUT");

	cookie->gpuVa = va;
	cookie->mmuReady = updated;
	return updated;
}


struct job_status {
	bool	done;
	bool	error;
	uint32	raw;
	uint32	stat;
	uint32	jsStatus;
	uint32	jsState;
};


// Build and run one write-value job. The descriptor lives at the start of the
// BO; the target can be any GPU address the caller chooses (a mapped word for
// the normal test, an unmapped one for the fault test).
static bool
submit_write_value_job(mali_cookie* cookie, uint64 targetVa,
	struct job_status* status, uint32* _value)
{
	const uint32 slot = 0;
	const uint64 chainVa = cookie->gpuVa + MALI_CHAIN_OFFSET;

	memset(status, 0, sizeof(*status));

	uint8* descriptor = (uint8*)cookie->bo + MALI_CHAIN_OFFSET;
	memset(descriptor, 0, 64);
	struct mali_job_header* header = (struct mali_job_header*)descriptor;
	header->flags = MALI_JOB_64BIT | MALI_JOB_TYPE_WRITE_VALUE;
	header->fault_pointer = cookie->gpuVa + MALI_TARGET_OFFSET;
	*(uint64*)(descriptor + 0x20) = targetVa;
	*(uint32*)(descriptor + 0x28) = MALI_WRITE_VALUE_ZERO;
	*(uint32*)((uint8*)cookie->bo + MALI_TARGET_OFFSET) = 0xdeadbeef;

	cache_clean_invalidate(descriptor, 64);
	cache_clean_invalidate((uint8*)cookie->bo + MALI_TARGET_OFFSET, 4);

	reg_write(cookie->gpu, GPU_JOB_INT_CLEAR, 0x10001u << slot);
	reg_write64(cookie->gpu, GPU_JS(slot) + JS_AFFINITY, 0xf);
	reg_write64(cookie->gpu, GPU_JS(slot) + JS_AFFINITY_NEXT, 0xf);
	reg_write(cookie->gpu, GPU_JS(slot) + JS_CONFIG, JS_CONFIG_VALUE);
	reg_write(cookie->gpu, GPU_JS(slot) + JS_CONFIG_NEXT, JS_CONFIG_VALUE);
	reg_write64(cookie->gpu, GPU_JS(slot) + JS_HEAD_NEXT, chainVa);
	reg_write(cookie->gpu, GPU_JS(slot) + JS_COMMAND_NEXT, JS_COMMAND_START);

	bigtime_t deadline = system_time() + 1000 * 1000;
	for (;;) {
		const uint32 raw = reg_read(cookie->gpu, GPU_JOB_INT_RAWSTAT);
		if ((raw & (1u << (16 + slot))) != 0) {
			status->error = true;
			break;
		}
		if ((raw & (1u << slot)) != 0) {
			status->done = true;
			break;
		}
		if (system_time() >= deadline)
			break;
		snooze(100);
	}

	status->raw = reg_read(cookie->gpu, GPU_JOB_INT_RAWSTAT);
	status->stat = reg_read(cookie->gpu, GPU_JOB_INT_STAT);
	status->jsStatus = reg_read(cookie->gpu, GPU_JS(slot) + JS_STATUS);
	reg_write(cookie->gpu, GPU_JOB_INT_CLEAR, 0x10001u << slot);
	status->jsState = reg_read(cookie->gpu, GPU_JOB_INT_JS_STATE);

	cache_clean_invalidate(cookie->bo, cookie->boSize);
	*_value = *(uint32*)((uint8*)cookie->bo + MALI_TARGET_OFFSET);

	return status->done;
}


static bool
bring_up(mali_cookie* cookie, bool full)
{
	if (!power_on(cookie)) {
		say(cookie, "stopped: GPU power domain did not come up\n");
		return false;
	}
	if (!identify(cookie)) {
		say(cookie, "stopped: GPU_ID mismatch\n");
		return false;
	}
	if (!full)
		return true;

	if (!soft_reset(cookie)) {
		say(cookie, "stopped: reset failed\n");
		return false;
	}
	// Power the units before the configuration writes; the reference applies
	// the revision quirks after the units are up, and on this unit the config
	// registers read back zero if written while they are down.
	power_units(cookie);
	configure(cookie);
	return true;
}


static void
run_p1(mali_cookie* cookie, bool full)
{
	cookie->reportLength = 0;

	if (!bring_up(cookie, full))
		return;
	if (full)
		say(cookie, "P1 done; GPU left powered and clocked\n");
}


static void
run_mmu(mali_cookie* cookie)
{
	cookie->reportLength = 0;

	if (!bring_up(cookie, true)) {
		say(cookie, "P2 stopped: bring-up failed\n");
		return;
	}
	if (setup_mmu(cookie))
		say(cookie, "P2 done; AS0 maps one page\n");
	else
		say(cookie, "P2 stopped: MMU setup failed\n");
}


static void
run_job(mali_cookie* cookie)
{
	cookie->reportLength = 0;

	if (!bring_up(cookie, true)) {
		say(cookie, "P3 stopped: bring-up failed\n");
		return;
	}
	if (!setup_mmu(cookie)) {
		say(cookie, "P3 stopped: MMU setup failed\n");
		return;
	}

	struct job_status status;
	uint32 value = 0;
	const uint64 targetVa = cookie->gpuVa + MALI_TARGET_OFFSET;
	bool done = submit_write_value_job(cookie, targetVa, &status, &value);

	say(cookie, "job: slot 0 chain %#" B_PRIx64 " target %#" B_PRIx64
		" value %#08" B_PRIx32 " -> %#08" B_PRIx32 "\n",
		cookie->gpuVa + MALI_CHAIN_OFFSET, targetVa, (uint32)0xdeadbeef,
		value);
	say(cookie, "job: rawstat %#08" B_PRIx32 " stat %#08" B_PRIx32
		" JS_STATUS %#08" B_PRIx32 " JS_STATE %#08" B_PRIx32 " -> %s\n",
		status.raw, status.stat, status.jsStatus, status.jsState,
		status.done ? "done" : (status.error ? "ERROR" : "TIMEOUT"));

	if (done && value == 0)
		say(cookie, "P3 done; write-value job completed and read back\n");
	else
		say(cookie, "P3 failed; see the job lines\n");
}


static bool
recover_gpu(mali_cookie* cookie)
{
	if (!soft_reset(cookie)) {
		say(cookie, "recover: reset failed\n");
		return false;
	}
	power_units(cookie);
	configure(cookie);
	if (!setup_mmu(cookie)) {
		say(cookie, "recover: MMU setup failed\n");
		return false;
	}

	struct job_status status;
	uint32 value = 0;
	bool done = submit_write_value_job(cookie,
		cookie->gpuVa + MALI_TARGET_OFFSET, &status, &value);
	say(cookie, "recover: valid job %s, target %#08" B_PRIx32
		" -> %#08" B_PRIx32 " (JS_STATUS %#08" B_PRIx32 ")\n",
		done ? "done" : "failed", (uint32)0xdeadbeef, value,
		status.jsStatus);
	return done && value == 0;
}


static void
run_fault(mali_cookie* cookie)
{
	cookie->reportLength = 0;

	if (!bring_up(cookie, true)) {
		say(cookie, "P4 stopped: bring-up failed\n");
		return;
	}
	if (!setup_mmu(cookie)) {
		say(cookie, "P4 stopped: MMU setup failed\n");
		return;
	}

	// Keep every GPU interrupt masked so a fault cannot reach an unhandled
	// IRQ; the raw status registers still record it.
	reg_write(cookie->gpu, GPU_INT_MASK, 0);
	reg_write(cookie->gpu, GPU_JOB_INT_MASK, 0);
	reg_write(cookie->gpu, GPU_MMU_INT_MASK, 0);
	reg_write(cookie->gpu, GPU_INT_CLEAR, 0xffffffff);
	reg_write(cookie->gpu, GPU_JOB_INT_CLEAR, 0x10001u);
	reg_write(cookie->gpu, GPU_MMU_INT_CLEAR, 0xffffffff);

	// The second page of the buffer is deliberately unmapped.
	const uint64 badTarget = cookie->gpuVa + 0x2000;
	struct job_status status;
	uint32 value = 0;
	submit_write_value_job(cookie, badTarget, &status, &value);

	const uint32 asBase = GPU_AS(0);
	const uint32 gpuRaw = reg_read(cookie->gpu, GPU_INT_RAWSTAT);
	const uint32 faultStatus = reg_read(cookie->gpu, GPU_FAULT_STATUS);
	const uint64 faultAddress = reg_read64(cookie->gpu, GPU_FAULT_ADDRESS);
	const uint32 mmuRaw = reg_read(cookie->gpu, GPU_MMU_INT_RAWSTAT);
	const uint32 mmuStat = reg_read(cookie->gpu, GPU_MMU_INT_STAT);
	const uint32 asFault = reg_read(cookie->gpu, asBase + AS_FAULTSTATUS);
	const uint64 asAddress
		= reg_read64(cookie->gpu, asBase + AS_FAULTADDRESS);
	const uint64 asExtra = reg_read64(cookie->gpu, asBase + AS_FAULTEXTRA);

	say(cookie, "fault: target %#" B_PRIx64 " (unmapped); job %s%s%s\n",
		badTarget, status.done ? "done " : "",
		status.error ? "ERROR " : "",
		(!status.done && !status.error) ? "WATCHDOG" : "");
	say(cookie, "fault: rawstat %#08" B_PRIx32 " stat %#08" B_PRIx32
		" JS_STATUS %#08" B_PRIx32 " JS_STATE %#08" B_PRIx32 "\n",
		status.raw, status.stat, status.jsStatus, status.jsState);
	say(cookie, "fault: GPU_INT_RAWSTAT %#08" B_PRIx32
		" GPU_FAULT_STATUS %#08" B_PRIx32 " GPU_FAULT_ADDRESS %#"
		B_PRIx64 "\n", gpuRaw, faultStatus, faultAddress);
	say(cookie, "fault: MMU_RAWSTAT %#08" B_PRIx32 " MMU_STAT %#08"
		B_PRIx32 " AS0_FAULTSTATUS %#08" B_PRIx32 " AS0_ADDRESS %#"
		B_PRIx64 " extra %#" B_PRIx64 "\n", mmuRaw, mmuStat, asFault,
		asAddress, asExtra);

	if (!status.done && !status.error) {
		// Watchdog expired: stop the slot before resetting.
		reg_write(cookie->gpu, GPU_JS(0) + JS_COMMAND,
			JS_COMMAND_HARD_STOP);
		snooze(1000);
		say(cookie, "fault: watchdog hard-stop, JS_STATUS %#08" B_PRIx32
			" JS_STATE %#08" B_PRIx32 "\n",
			reg_read(cookie->gpu, GPU_JS(0) + JS_STATUS),
			reg_read(cookie->gpu, GPU_JOB_INT_JS_STATE));
	}

	reg_write(cookie->gpu, GPU_JOB_INT_CLEAR, 0x10001u);
	reg_write(cookie->gpu, GPU_INT_CLEAR, 0xffffffff);
	reg_write(cookie->gpu, GPU_MMU_INT_CLEAR, 0xffffffff);

	bool fault = status.error || (!status.done && !status.error)
		|| asFault != 0 || gpuRaw != 0 || faultStatus != 0;
	say(cookie, "fault: %s; resetting\n", fault ? "captured" : "NOT captured");

	if (recover_gpu(cookie))
		say(cookie, "P4 done; fault captured and GPU recovered\n");
	else
		say(cookie, "P4 failed; recovery did not complete\n");
}


static void
run_off(mali_cookie* cookie)
{
	cookie->reportLength = 0;

	if (!cookie->saved) {
		say(cookie, "off: nothing was changed\n");
		return;
	}

	// Put back the two gates and the domain exactly as they were found.
	reg_write(cookie->cru, CRU_CLKGATE_CON(13),
		(cookie->clkgate13 & CRU_GPU_PRE_GATE)
			? ((uint32)CRU_GPU_PRE_GATE << 16) | CRU_GPU_PRE_GATE
			: ((uint32)CRU_GPU_PRE_GATE << 16));
	reg_write(cookie->cru, CRU_CLKGATE_CON(30),
		(cookie->clkgate30 & CRU_GPU_GATES)
			? ((uint32)CRU_GPU_GATES << 16) | (cookie->clkgate30
				& CRU_GPU_GATES)
			: ((uint32)CRU_GPU_GATES << 16));
	reg_write(cookie->cru, CRU_CLKSEL_CON(13),
		cookie->clksel13 | (0xffu << 16));

	if (cookie->poweredByUs) {
		reg_write(cookie->pmu, PMU_IDLE_REQ,
			(cookie->idleReq & 1u) | (1u << 16));
		reg_write(cookie->pmu, PMU_PWRDN_CON,
			(uint32)PMU_PD_GPU | ((uint32)PMU_PD_GPU << 16));
		wait_for(cookie->pmu, PMU_PWRDN_ST, PMU_PD_GPU, PMU_PD_GPU,
			MALI_TIMEOUT);
		cookie->poweredByUs = false;
	}

	say(cookie, "off: CLKGATE_CON(13) %#08" B_PRIx32 " CLKGATE_CON(30)"
		" %#08" B_PRIx32 " PWRDN_ST %#08" B_PRIx32 "\n",
		reg_read(cookie->cru, CRU_CLKGATE_CON(13)),
		reg_read(cookie->cru, CRU_CLKGATE_CON(30)),
		reg_read(cookie->pmu, PMU_PWRDN_ST));
}


//	#pragma mark - driver module


static float
supports_device(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0)
		return 0.0f;

	if (!is_compatible(parent))
		return 0.0f;

	fdt_device* device;
	fdt_device_module_info* module = get_fdt(parent, &device);
	if (module == NULL)
		return 0.0f;
	int length = 0;
	const char* status = (const char*)module->get_prop(device, "status",
		&length);
	if (status != NULL && strcmp(status, "okay") != 0
		&& strcmp(status, "ok") != 0)
		return 0.0f;

	return 0.8f;
}


static status_t
register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Mali-T860 GPU" } },
		{}
	};
	return sDeviceManager->register_node(parent, MALI_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
init_driver(device_node* node, void** _cookie)
{
	device_node* fdtNode = sDeviceManager->get_parent_node(node);
	fdt_device* fdtDevice;
	fdt_device_module_info* fdtModule = fdtNode != NULL
		? get_fdt(fdtNode, &fdtDevice) : NULL;
	uint64 gpuBase = 0;
	uint64 gpuLength = 0;
	bool haveRegs = fdtModule != NULL
		&& fdtModule->get_reg(fdtDevice, 0, &gpuBase, &gpuLength);
	if (fdtNode != NULL)
		sDeviceManager->put_node(fdtNode);
	if (!haveRegs) {
		dprintf("mali: no register window in the device tree\n");
		return B_BAD_DATA;
	}

	mali_cookie* cookie = new(std::nothrow) mali_cookie;
	if (cookie == NULL)
		return B_NO_MEMORY;
	memset(cookie, 0, sizeof(*cookie));
	cookie->gpuArea = cookie->cruArea = cookie->pmuArea = -1;
	cookie->boArea = cookie->tableArea = -1;
	cookie->node = node;
	cookie->vmNextVa = MALI_VM_VA_BASE;
	mutex_init(&cookie->lock, "mali abi");

	cookie->gpuArea = map_physical_memory("mali gpu registers", gpuBase,
		MALI_GPU_REGS_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&cookie->gpu);
	cookie->cruArea = map_physical_memory("mali cru", MALI_CRU_BASE,
		MALI_AUX_REGS_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&cookie->cru);
	cookie->pmuArea = map_physical_memory("mali pmu", MALI_PMU_BASE,
		MALI_AUX_REGS_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&cookie->pmu);
	if (cookie->gpuArea < B_OK || cookie->cruArea < B_OK
			|| cookie->pmuArea < B_OK) {
		dprintf("mali: mapping the register windows failed\n");
		return B_ERROR;
	}

	dprintf("mali: attached, GPU window %#llx+%#llx (no hardware access "
		"until userland asks)\n", (unsigned long long)gpuBase,
		(unsigned long long)gpuLength);

	*_cookie = cookie;
	return B_OK;
}


static void
uninit_driver(void* _cookie)
{
	mali_cookie* cookie = (mali_cookie*)_cookie;
	if (cookie->governorStarted) {
		cookie->governorQuit = true;
		wait_for_thread(cookie->governorThread, NULL);
	}
	mutex_destroy(&cookie->lock);
	if (cookie->tableArea >= B_OK)
		delete_area(cookie->tableArea);
	if (cookie->boArea >= B_OK)
		delete_area(cookie->boArea);
	if (cookie->pmuArea >= B_OK)
		delete_area(cookie->pmuArea);
	if (cookie->cruArea >= B_OK)
		delete_area(cookie->cruArea);
	if (cookie->gpuArea >= B_OK)
		delete_area(cookie->gpuArea);
	delete cookie;
}


static status_t
register_child_devices(void* _cookie)
{
	mali_cookie* cookie = (mali_cookie*)_cookie;
	return sDeviceManager->publish_device(cookie->node, "gpu/mali",
		MALI_DEVICE_MODULE_NAME);
}


//	#pragma mark - ABI helpers


static mali_bo*
find_bo(mali_client* client, uint32 handle)
{
	for (uint32 i = 0; i < MALI_MAX_BOS; i++) {
		if (client->bos[i].used && client->bos[i].handle == handle)
			return &client->bos[i];
	}
	return NULL;
}


static mali_fence*
find_fence(mali_client* client, uint32 handle)
{
	for (uint32 i = 0; i < MALI_MAX_FENCES; i++) {
		if (client->fences[i].used && client->fences[i].handle == handle)
			return &client->fences[i];
	}
	return NULL;
}


static uint32
create_fence(mali_client* client, status_t status)
{
	for (uint32 i = 0; i < MALI_MAX_FENCES; i++) {
		if (client->fences[i].used)
			continue;
		client->fences[i].used = true;
		client->fences[i].handle = client->nextFenceHandle++;
		client->fences[i].signalled = true;
		client->fences[i].status = status;
		return client->fences[i].handle;
	}
	return 0;
}


// Bring the GPU up for the ABI the first time it is used. The bring-up test
// BO at 0x80000 and the AS0 tables are shared with the text interface; the
// two interfaces must not be mixed after this point.
static bool
ensure_abi_ready(mali_cookie* cookie)
{
	if (cookie->abiReady)
		return true;

	cookie->reportLength = 0;
	if (!bring_up(cookie, true))
		return false;
	if (!setup_mmu(cookie))
		return false;

	cookie->abiReady = true;
	cookie->vmUsed = false;
	cookie->vmHandle = 1;
	cookie->vmNextVa = MALI_VM_VA_BASE;
	cookie->vaFreeCount = 0;
	cookie->vaExhausted = false;
	return true;
}


static bool
update_as(mali_cookie* cookie)
{
	cache_clean_invalidate(cookie->tables, MALI_MMU_TABLES);
	if (!wait_as_idle(cookie, 0, 100 * 1000))
		return false;
	reg_write(cookie->gpu, GPU_AS(0) + AS_COMMAND, AS_COMMAND_UPDATE);
	if (!wait_as_idle(cookie, 0, 100 * 1000))
		return false;

	// Page-table changes must invalidate the MMU's cached translations and
	// walk entries for the changed range; lock the whole space and flush it.
	reg_write64(cookie->gpu, GPU_AS(0) + AS_LOCKADDR, MALI_AS_LOCK_ALL);
	reg_write(cookie->gpu, GPU_AS(0) + AS_COMMAND, AS_COMMAND_LOCK);
	if (!wait_as_idle(cookie, 0, 100 * 1000))
		return false;
	reg_write(cookie->gpu, GPU_AS(0) + AS_COMMAND, AS_COMMAND_FLUSH_PT);
	return wait_as_idle(cookie, 0, 100 * 1000);
}


// Recover from a submit that faulted or never completed. A job stalled on a
// terminal MMU fault stays ACTIVE; a hard stop alone does not clear the slot,
// so every later submit would time out until a reboot. Reset the engine and
// re-arm the configuration and the existing address space.
static bool
reset_after_failure(mali_cookie* cookie)
{
	if (!soft_reset(cookie))
		return false;
	power_units(cookie);
	configure(cookie);
	const bool armed = program_as(cookie) && update_as(cookie);
	reg_write(cookie->gpu, GPU_JOB_INT_CLEAR, 0xffffffff);
	reg_write(cookie->gpu, GPU_MMU_INT_CLEAR, 0xffffffff);
	return armed;
}


static void
clear_pte_range(mali_cookie* cookie, uint64 va, uint32 pageCount)
{
	for (uint32 i = 0; i < pageCount; i++) {
		const uint64 pageVa = va + (uint64)i * B_PAGE_SIZE;
		uint64* l3 = l3_for_va(cookie, pageVa);
		if (l3 != NULL)
			l3[(pageVa >> 12) & 0x1ff] = 0;
	}
}


static void
clear_bo_ptes(mali_cookie* cookie, mali_bo* bo)
{
	clear_pte_range(cookie, bo->gpuVa, bo->pageCount);
}


static void
free_bo(mali_client* client, mali_bo* bo)
{
	mali_cookie* cookie = client->driver;

	if (bo->mapped) {
		clear_bo_ptes(cookie, bo);
		update_as(cookie);
		free_va(cookie, bo->gpuVa, bo->size);
		bo->mapped = false;
	}
	// The clone lives in the caller's team; FREE runs in that team, so the
	// driver releases it here. Mesa must not munmap it itself.
	if (bo->mapArea >= B_OK)
		delete_area(bo->mapArea);
	if (bo->area >= B_OK)
		delete_area(bo->area);
	free(bo->pages);
	if (cookie->boCount > 0)
		cookie->boCount--;

	memset(bo, 0, sizeof(*bo));
	bo->area = -1;
	bo->mapArea = -1;
}


static void
client_cleanup(mali_client* client)
{
	for (uint32 i = 0; i < MALI_MAX_BOS; i++) {
		if (client->bos[i].used)
			free_bo(client, &client->bos[i]);
	}
}


static status_t
abi_version(mali_cookie* cookie, void* buffer, size_t length)
{
	if (length != sizeof(struct mali_abi_version))
		return B_BAD_VALUE;

	struct mali_abi_version version;
	if (user_memcpy(&version, buffer, sizeof(version)) != B_OK)
		return B_BAD_ADDRESS;
	if (version.major != MALI_ABI_MAJOR)
		return B_NOT_SUPPORTED;

	version.major = MALI_ABI_MAJOR;
	version.minor = MALI_ABI_MINOR;
	version.gpu_id = cookie->abiReady ? reg_read(cookie->gpu, GPU_ID) : 0;
	version.caps = MALI_CAP_PAGE_BACKED | MALI_CAP_SYNC_RANGE
		| MALI_CAP_SUBMIT;
	version.max_bo_size = MALI_MAX_BO_SIZE;
	version.va_base = MALI_VM_VA_BASE;
	version.va_size = MALI_VM_VA_SIZE;
	version.max_bo_count = MALI_MAX_BOS;
	memset(version.reserved, 0, sizeof(version.reserved));

	return user_memcpy(buffer, &version, sizeof(version));
}


static status_t
abi_vm_create(mali_cookie* cookie, void* buffer, size_t length)
{
	if (length != sizeof(struct mali_vm_create))
		return B_BAD_VALUE;

	struct mali_vm_create args;
	if (user_memcpy(&args, buffer, sizeof(args)) != B_OK)
		return B_BAD_ADDRESS;
	if (args.flags != 0)
		return B_BAD_VALUE;
	if (!ensure_abi_ready(cookie))
		return B_ERROR;

	if (!cookie->vmUsed) {
		cookie->vmNextVa = MALI_VM_VA_BASE;
		cookie->vaFreeCount = 0;
		cookie->vaExhausted = false;
	}
	cookie->vmUsed = true;
	memset(args.reserved, 0, sizeof(args.reserved));
	args.handle = cookie->vmHandle;

	return user_memcpy(buffer, &args, sizeof(args));
}


static status_t
abi_vm_destroy(mali_cookie* cookie, void* buffer, size_t length)
{
	if (length != sizeof(struct mali_vm_destroy))
		return B_BAD_VALUE;

	struct mali_vm_destroy args;
	if (user_memcpy(&args, buffer, sizeof(args)) != B_OK)
		return B_BAD_ADDRESS;
	if (args.handle != cookie->vmHandle)
		return B_BAD_VALUE;
	if (cookie->boCount != 0)
		return B_BUSY;

	cookie->vmUsed = false;
	cookie->vmNextVa = MALI_VM_VA_BASE;
	cookie->vaFreeCount = 0;
	cookie->vaExhausted = false;
	memset(args.reserved, 0, sizeof(args.reserved));
	args.handle = 0;

	return user_memcpy(buffer, &args, sizeof(args));
}


static status_t
abi_alloc(mali_client* client, void* buffer, size_t length)
{
	if (length != sizeof(struct mali_bo_alloc))
		return B_BAD_VALUE;

	struct mali_bo_alloc args;
	if (user_memcpy(&args, buffer, sizeof(args)) != B_OK)
		return B_BAD_ADDRESS;

	mali_cookie* cookie = client->driver;
	if ((args.flags & ~MALI_BO_ALL_FLAGS) != 0 || args.size == 0
			|| args.size > MALI_MAX_BO_SIZE)
		return B_BAD_VALUE;
	if (!ensure_abi_ready(cookie))
		return B_ERROR;
	if (!cookie->vmUsed || args.vm != cookie->vmHandle)
		return B_BAD_VALUE;

	const uint32 pageCount
		= (uint32)((args.size + B_PAGE_SIZE - 1) / B_PAGE_SIZE);
	const uint64 size = (uint64)pageCount * B_PAGE_SIZE;
	if (pageCount == 0)
		return B_BAD_VALUE;

	mali_bo* bo = NULL;
	for (uint32 i = 0; i < MALI_MAX_BOS; i++) {
		if (!client->bos[i].used) {
			bo = &client->bos[i];
			break;
		}
	}
	if (bo == NULL) {
		if (!cookie->boExhausted)
			dprintf("mali: BO table full (%d slots)\n", MALI_MAX_BOS);
		cookie->boExhausted = true;
		return B_NO_MEMORY;
	}
	cookie->boExhausted = false;

	const uint64 va = alloc_va(cookie, size);
	if (va == 0)
		return B_BUFFER_OVERFLOW;

	void* cpu = NULL;
	area_id area = create_area("mali bo", &cpu, B_ANY_KERNEL_ADDRESS, size,
		B_FULL_LOCK,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA | B_CLONEABLE_AREA);
	if (area < B_OK) {
		free_va(cookie, va, size);
		return area;
	}

	// The GPU is not coherent with the CPU. Unless the caller asks for a
	// write-back mapping and does its own cache maintenance, BOs must be
	// mapped non-cacheable so CPU stores reach memory before the GPU reads
	// them, and GPU stores reach memory before the CPU reads them. The clone
	// below inherits the memory type.
	if ((args.flags & MALI_BO_CACHED) == 0) {
		status_t typeStatus = vm_set_area_memory_type(area, 0,
			B_WRITE_COMBINING_MEMORY);
		if (typeStatus != B_OK) {
			delete_area(area);
			free_va(cookie, va, size);
			return typeStatus;
		}
	}

	phys_addr_t* pages = (phys_addr_t*)malloc(
		pageCount * sizeof(phys_addr_t));
	physical_entry* entries = (physical_entry*)malloc(
		pageCount * sizeof(physical_entry));
	if (pages == NULL || entries == NULL) {
		free(pages);
		free(entries);
		delete_area(area);
		free_va(cookie, va, size);
		return B_NO_MEMORY;
	}

	uint32 entryCount = pageCount;
	status_t mapStatus = get_memory_map_etc(B_CURRENT_TEAM, cpu, size, entries,
		&entryCount);
	if (mapStatus != B_OK) {
		free(pages);
		free(entries);
		delete_area(area);
		free_va(cookie, va, size);
		return mapStatus;
	}
	uint32 filled = 0;
	for (uint32 i = 0; i < entryCount && filled < pageCount; i++) {
		const uint64 runPages = (entries[i].size + B_PAGE_SIZE - 1)
			/ B_PAGE_SIZE;
		for (uint64 j = 0; j < runPages && filled < pageCount; j++)
			pages[filled++] = entries[i].address + j * B_PAGE_SIZE;
	}
	free(entries);
	if (filled != pageCount) {
		free(pages);
		delete_area(area);
		free_va(cookie, va, size);
		return B_ERROR;
	}

	for (uint32 i = 0; i < pageCount; i++) {
		if (pages[i] >= (1ull << 40)) {
			free(pages);
			delete_area(area);
			free_va(cookie, va, size);
			return B_BAD_VALUE;
		}
	}

	for (uint32 i = 0; i < pageCount; i++) {
		const uint64 pageVa = va + (uint64)i * B_PAGE_SIZE;
		uint64* l3 = l3_for_va(cookie, pageVa);
		if (l3 == NULL) {
			clear_pte_range(cookie, va, pageCount);
			update_as(cookie);
			free(pages);
			delete_area(area);
			free_va(cookie, va, size);
			return B_BAD_VALUE;
		}
		uint64 attributes = MALI_AS_SHAREABLE | MALI_AS_ACCESS | 0x1;
		if ((args.flags & MALI_BO_EXEC) == 0)
			attributes |= MALI_AS_XN;
		l3[(pageVa >> 12) & 0x1ff]
			= (pages[i] & ~(uint64)(B_PAGE_SIZE - 1)) | attributes;
	}
	if (!update_as(cookie)) {
		clear_pte_range(cookie, va, pageCount);
		update_as(cookie);
		free(pages);
		delete_area(area);
		free_va(cookie, va, size);
		return B_ERROR;
	}

	void* mapAddress = NULL;
	area_id mapArea = -1;
	if ((args.flags & MALI_BO_NO_CPU_MAP) == 0) {
		mapArea = vm_clone_area(B_CURRENT_TEAM, "mali bo map",
			&mapAddress, B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA, 0,
			area, true);
		if (mapArea < B_OK) {
			clear_pte_range(cookie, va, pageCount);
			update_as(cookie);
			free(pages);
			delete_area(area);
			free_va(cookie, va, size);
			return mapArea;
		}
	}

	bo->used = true;
	bo->handle = client->nextBoHandle++;
	bo->area = area;
	bo->mapArea = mapArea;
	bo->cpu = cpu;
	bo->pages = pages;
	bo->pageCount = pageCount;
	bo->size = size;
	bo->gpuVa = va;
	bo->flags = args.flags;
	bo->mapped = true;
	cookie->boCount++;

	// Bring-up aid: identify the early pools by handle, size and exec flag.
	if (bo->handle <= 32) {
		dprintf("mali: alloc handle %u va %#" B_PRIx64 " size %" B_PRIu64
			" flags %#x\n", bo->handle, va, size, args.flags);
	}

	args.handle = bo->handle;
	args.gpu_va = va;
	args.map_address = (uint64)(addr_t)mapAddress;
	args.map_size = mapArea >= B_OK ? size : 0;
	args.map_area = mapArea;
	args.reserved0 = 0;
	memset(args.reserved, 0, sizeof(args.reserved));

	return user_memcpy(buffer, &args, sizeof(args));
}


static status_t
abi_free(mali_client* client, void* buffer, size_t length)
{
	if (length != sizeof(struct mali_bo_free))
		return B_BAD_VALUE;

	struct mali_bo_free args;
	if (user_memcpy(&args, buffer, sizeof(args)) != B_OK)
		return B_BAD_ADDRESS;

	mali_bo* bo = find_bo(client, args.handle);
	if (bo == NULL)
		return B_BAD_VALUE;

	free_bo(client, bo);
	return B_OK;
}


static status_t
abi_sync(mali_client* client, void* buffer, size_t length)
{
	if (length != sizeof(struct mali_bo_sync))
		return B_BAD_VALUE;

	struct mali_bo_sync args;
	if (user_memcpy(&args, buffer, sizeof(args)) != B_OK)
		return B_BAD_ADDRESS;
	if ((args.flags & ~MALI_SYNC_ALL_FLAGS) != 0)
		return B_BAD_VALUE;

	mali_bo* bo = find_bo(client, args.handle);
	if (bo == NULL || !bo->mapped)
		return B_BAD_VALUE;
	// GPU-only buffers have no CPU mapping: the CPU never writes or reads them
	// (the tiler heap and varying buffers), so there is nothing to clean or
	// invalidate. Syncing the 128 MiB tiler heap would otherwise dominate every
	// draw submit.
	if ((bo->flags & MALI_BO_NO_CPU_MAP) != 0)
		return B_OK;
	if (args.offset > bo->size)
		return B_BAD_VALUE;

	uint64 size = args.size;
	if (size == 0)
		size = bo->size - args.offset;
	if (size > bo->size - args.offset)
		return B_BAD_VALUE;
	if (size == 0)
		return B_OK;

	// Direction-aware maintenance: the backend syncs the whole handle set in
	// both directions around every submit. Clean for the GPU's reads,
	// invalidate for the CPU's reads.
	if (args.flags == MALI_SYNC_TO_DEVICE)
		cache_clean((uint8*)bo->cpu + args.offset, (size_t)size);
	else if (args.flags == MALI_SYNC_FROM_DEVICE)
		cache_invalidate((uint8*)bo->cpu + args.offset, (size_t)size);
	else
		cache_clean_invalidate((uint8*)bo->cpu + args.offset, (size_t)size);
	return B_OK;
}


static mali_bo*
bo_for_va(mali_client* client, uint64 va, uint64* _offset)
{
	for (uint32 i = 0; i < MALI_MAX_BOS; i++) {
		mali_bo* bo = &client->bos[i];
		if (!bo->used || va < (uint32)bo->gpuVa)
			continue;
		const uint64 off = va - (uint32)bo->gpuVa;
		if (off < bo->size) {
			*_offset = off;
			return bo;
		}
	}
	return NULL;
}

static void
dump_words(mali_client* client, const char* what, uint64 va, uint32 count)
{
	uint64 off = 0;
	mali_bo* bo = bo_for_va(client, va, &off);
	if (bo == NULL)
		return;
	if (count > 32)
		count = 32;
	if (off + (uint64)count * 4 > bo->size)
		count = (uint32)((bo->size - off) / 4);
	if (count == 0)
		return;
	const uint32* words = (const uint32*)((uint8*)bo->cpu + off);
	cache_clean_invalidate((void*)words, count * 4);
	char line[512];
	int pos = snprintf(line, sizeof(line), "mali: %s %#" B_PRIx64 ":",
		what, va);
	for (uint32 k = 0; k < count && pos < (int)sizeof(line); k++) {
		pos += snprintf(line + pos, sizeof(line) - pos,
			" %08" B_PRIx32, words[k]);
	}
	dprintf("%s\n", line);
}

// On Midgard the tiler job's Draw descriptor carries the fragment RSD
// (pan_jm.c jm_emit_tiler_draw: cfg.state = rsd[MESA_SHADER_FRAGMENT]).
// Follow the chain past write-value jobs to the Draw-bearing job and dump
// the Draw, the RSD, the shader's first instructions and the first texture
// descriptor.
static void
dump_chain_state(mali_client* client, uint64 chainVa)
{
	uint64 jobVa = chainVa;
	for (uint32 hop = 0; hop < 4 && jobVa != 0; hop++) {
		uint64 hoff = 0;
		mali_bo* hbo = bo_for_va(client, jobVa, &hoff);
		if (hbo == NULL || hoff + 64 > hbo->size)
			return;
		const uint32* hdr = (const uint32*)((uint8*)hbo->cpu + hoff);
		cache_clean_invalidate((void*)hdr, 64);
		const uint32 type = (hdr[4] >> 1) & 0x7f;
		const uint64 next = (uint64)hdr[6] | ((uint64)hdr[7] << 32);
		if (type >= 4 && type <= 7) {
			dump_words(client, "draw", jobVa + 64, 30);
			uint64 doff = 0;
			mali_bo* dbo = bo_for_va(client, jobVa + 64, &doff);
			if (dbo == NULL || doff + 120 > dbo->size)
				return;
			const uint32* draw = (const uint32*)(
				(uint8*)dbo->cpu + doff);
			cache_clean_invalidate((void*)draw, 120);
			const uint64 state = (uint64)draw[14]
				| ((uint64)draw[15] << 32);
			const uint64 textures = (uint64)draw[8]
				| ((uint64)draw[9] << 32);
			dump_words(client, "rsd", state, 8);
			uint64 soff = 0;
			mali_bo* sbo = bo_for_va(client, state, &soff);
			if (sbo != NULL && soff + 8 <= sbo->size) {
				const uint32* rsd = (const uint32*)(
					(uint8*)sbo->cpu + soff);
				cache_clean_invalidate((void*)rsd, 8);
				const uint64 shader = ((uint64)rsd[0]
					| ((uint64)rsd[1] << 32))
					& ~(uint64)0xF;
				dump_words(client, "shader", shader, 16);
				const uint32 texCount
					= (rsd[2] >> 16) & 0xffff;
				const uint64 samplers = (uint64)draw[10]
					| ((uint64)draw[11] << 32);
				const uint32 smpCount = rsd[2] & 0xffff;
				for (uint32 t = 0; t < texCount && t < 4; t++) {
					uint64 toff = 0;
					mali_bo* tbo = bo_for_va(client,
						textures + (uint64)t * 8, &toff);
					if (tbo == NULL || toff + 8 > tbo->size)
						continue;
					uint64 desc = 0;
					cache_clean_invalidate(
						(uint8*)tbo->cpu + toff, 8);
					memcpy(&desc, (uint8*)tbo->cpu + toff, 8);
					char what[16];
					snprintf(what, sizeof(what), "tex%u", t);
					dump_words(client, what, desc, 32);
				}
				for (uint32 sm = 0; sm < smpCount && sm < 4; sm++) {
					uint64 smoff = 0;
					mali_bo* smbo = bo_for_va(client,
						samplers + (uint64)sm * 8, &smoff);
					if (smbo == NULL || smoff + 8 > smbo->size)
						continue;
					uint64 desc = 0;
					cache_clean_invalidate(
						(uint8*)smbo->cpu + smoff, 8);
					memcpy(&desc, (uint8*)smbo->cpu + smoff, 8);
					char what[16];
					snprintf(what, sizeof(what), "smp%u", sm);
					dump_words(client, what, desc, 4);
				}
			}
			return;
		}
		jobVa = next;
	}
}

static status_t
abi_submit(mali_client* client, void* buffer, size_t length)
{
	if (length != sizeof(struct mali_submit))
		return B_BAD_VALUE;

	struct mali_submit args;
	if (user_memcpy(&args, buffer, sizeof(args)) != B_OK)
		return B_BAD_ADDRESS;

	mali_cookie* cookie = client->driver;
	if (args.flags != 0)
		return B_BAD_VALUE;
	if (!ensure_abi_ready(cookie))
		return B_ERROR;
	if (!cookie->vmUsed || args.vm != cookie->vmHandle)
		return B_BAD_VALUE;
	if ((args.chain_va & 63) != 0)
		return B_BAD_VALUE;

	mali_bo* chainBo = NULL;
	for (uint32 i = 0; i < MALI_MAX_BOS; i++) {
		mali_bo* bo = &client->bos[i];
		if (bo->used && bo->mapped && args.chain_va >= bo->gpuVa
				&& args.chain_va < bo->gpuVa + bo->size) {
			chainBo = bo;
			break;
		}
	}
	if (chainBo == NULL)
		return B_BAD_VALUE;

	uint64 timeout = args.timeout_ns != 0 ? args.timeout_ns : 1000000000ull;
	if (timeout > 5000000000ull)
		timeout = 5000000000ull;
	const bigtime_t deadline = system_time() + timeout / 1000;

	// Midgard job slots have fixed roles: fragment chains run on slot 0 and
	// vertex/tiler chains on slot 1. The class comes from Mesa's submit
	// requirements (PANFROST_JD_REQ_FS is bit 0). A zero word is either a
	// vertex/tiler chain or a chain from a pre-0.6 client that does not send
	// requirements; fall back to the chain header for those. A stale read
	// still selects the vertex slot, which is right for vertex/tiler chains.
	uint32 slot;
	if ((args.requirements & 1) != 0) {
		slot = 0;
	} else {
		const uint8* chainStart = (const uint8*)chainBo->cpu
			+ (args.chain_va - chainBo->gpuVa);
		uint32 firstFlags;
		cache_clean_invalidate((void*)chainStart, 64);
		memcpy(&firstFlags, chainStart + 16, sizeof(firstFlags));
		const uint32 firstType = (firstFlags >> 1) & 0x7f;
		slot = firstType == 9 ? 0 : 1;	// 9 = fragment job
	}

	reg_write(cookie->gpu, GPU_JOB_INT_CLEAR, 0x10001u << slot);
	reg_write64(cookie->gpu, GPU_JS(slot) + JS_AFFINITY, 0xf);
	reg_write64(cookie->gpu, GPU_JS(slot) + JS_AFFINITY_NEXT, 0xf);
	reg_write(cookie->gpu, GPU_JS(slot) + JS_CONFIG, JS_CONFIG_VALUE);
	reg_write(cookie->gpu, GPU_JS(slot) + JS_CONFIG_NEXT, JS_CONFIG_VALUE);
	reg_write64(cookie->gpu, GPU_JS(slot) + JS_HEAD_NEXT, args.chain_va);
	reg_write(cookie->gpu, GPU_JS(slot) + JS_COMMAND_NEXT,
		JS_COMMAND_START);

	if ((args.requirements & 1) == 0)
		client->lastTilerChain = args.chain_va;

	bool done = false;
	bool error = false;
	for (;;) {
		const uint32 raw = reg_read(cookie->gpu, GPU_JOB_INT_RAWSTAT);
		if ((raw & (1u << (16 + slot))) != 0) {
			error = true;
			break;
		}
		// A faulting job reports the exception in JS_STATUS; the job
		// interrupt error bit is not raised for every fault class, so
		// detect fault codes (>= 0x40) instead of waiting the timeout.
		if ((reg_read(cookie->gpu, GPU_JS(slot) + JS_STATUS) & 0x7f)
				>= 0x40) {
			error = true;
			break;
		}
		// The MMU fault interrupt is sticky and stops the address space;
		// waiting for the job interrupt after one has fired only burns
		// the full timeout.
		if (reg_read(cookie->gpu, GPU_MMU_INT_RAWSTAT) != 0) {
			error = true;
			break;
		}
		if ((raw & (1u << slot)) != 0) {
			done = true;
			break;
		}
		if (system_time() >= deadline)
			break;
		snooze(100);
	}

	const uint32 status = reg_read(cookie->gpu, GPU_JS(slot) + JS_STATUS);
	reg_write(cookie->gpu, GPU_JOB_INT_CLEAR, 0x10001u << slot);
	if (!done && !error) {
		reg_write(cookie->gpu, GPU_JS(slot) + JS_COMMAND,
			JS_COMMAND_HARD_STOP);
		snooze(1000);
	}

	if (!done) {
		// A job fault is a bring-up blocker; capture enough state to tell a
		// descriptor problem from an MMU one without another boot.
		const uint32 jobInt = reg_read(cookie->gpu, GPU_JOB_INT_RAWSTAT);
		const uint32 jsState = reg_read(cookie->gpu, GPU_JOB_INT_JS_STATE);
		const uint32 mmuInt = reg_read(cookie->gpu, GPU_MMU_INT_RAWSTAT);
		const uint32 gpuInt = reg_read(cookie->gpu, GPU_INT_RAWSTAT);
		const uint32 faultStatus = reg_read(cookie->gpu, GPU_FAULT_STATUS);
		const uint64 faultAddress = reg_read64(cookie->gpu,
			GPU_FAULT_ADDRESS);
		const uint32 asFault = reg_read(cookie->gpu,
			GPU_AS(0) + AS_FAULTSTATUS);
		const uint64 asAddress = reg_read64(cookie->gpu,
			GPU_AS(0) + AS_FAULTADDRESS);
		const uint64 head = reg_read64(cookie->gpu, GPU_JS(slot) + JS_HEAD);

		uint32 words[8];
		memset(words, 0, sizeof(words));
		const uint8* chainCpu = (const uint8*)chainBo->cpu
			+ (args.chain_va - chainBo->gpuVa);
		cache_clean_invalidate((void*)chainCpu, sizeof(words));
		memcpy(words, chainCpu, sizeof(words));

		dprintf("mali: submit chain %#" B_PRIx64 " failed: slot %u requirements"
			" %#x JS_STATUS %#08" B_PRIx32 " JS_STATE %#08" B_PRIx32
			" JOB_INT %#08" B_PRIx32
			" MMU_INT %#08" B_PRIx32 " AS_FAULT %#08" B_PRIx32
			" AS_ADDR %#" B_PRIx64 " HEAD %#" B_PRIx64 "\n",
			args.chain_va, slot, args.requirements, status, jsState, jobInt,
			mmuInt, asFault, asAddress, head);
		dprintf("mali: GPU_INT %#08" B_PRIx32 " FAULT_STATUS %#08" B_PRIx32
			" FAULT_ADDRESS %#" B_PRIx64 "\n", gpuInt, faultStatus,
			faultAddress);
		dprintf("mali: chain words %#08" B_PRIx32 " %#08" B_PRIx32 " %#08"
			B_PRIx32 " %#08" B_PRIx32 " %#08" B_PRIx32 " %#08" B_PRIx32
			" %#08" B_PRIx32 " %#08" B_PRIx32 "\n", words[0], words[1],
			words[2], words[3], words[4], words[5], words[6], words[7]);
		dprintf("mali: job exception %#08" B_PRIx32 " fault_ptr %#"
			B_PRIx64 "\n", words[0],
			(uint64)words[2] | ((uint64)words[3] << 32));

		// The fault address is a 64-bit VA; a stuck high word is itself a
		// finding. Report which BO the low word would belong to.
		const uint32 asLow = (uint32)asAddress;
		bool found = false;
		for (uint32 i = 0; i < MALI_MAX_BOS; i++) {
			mali_bo* bo = &client->bos[i];
			if (!bo->used || asLow < (uint32)bo->gpuVa)
				continue;
			const uint64 offset = asLow - (uint32)bo->gpuVa;
			if (offset < bo->size) {
				dprintf("mali: fault address low %#08" B_PRIx32
					" in BO handle %u va %#" B_PRIx64 " size %" B_PRIu64
					" flags %#x offset %#" B_PRIx64 "\n",
					asLow, bo->handle, bo->gpuVa, bo->size, bo->flags,
					offset);
				found = true;
				break;
			}
		}
		if (!found) {
			dprintf("mali: fault address low %#08" B_PRIx32
				" not in any client BO\n", asLow);
		}

		// Dump the faulting memory and, for a fragment submit, the job
		// payload and the FBD it points at, so a bad pointer can be told
		// from a bad target without another boot.
		if (asAddress != 0) {
			for (uint32 i = 0; i < MALI_MAX_BOS; i++) {
				mali_bo* bo = &client->bos[i];
				if (!bo->used || asLow < (uint32)bo->gpuVa)
					continue;
				const uint64 off = asLow - (uint32)bo->gpuVa;
				if (off + 64 > bo->size)
					continue;
				const uint32* words
					= (const uint32*)((uint8*)bo->cpu + off);
				cache_clean_invalidate((void*)words, 64);
				char line[256];
				int pos = snprintf(line, sizeof(line),
					"mali: fault mem %#" B_PRIx64 ":", (uint64)asLow);
				for (uint32 k = 0; k < 16 && pos < (int)sizeof(line); k++) {
					pos += snprintf(line + pos, sizeof(line) - pos,
						" %08" B_PRIx32, words[k]);
				}
				dprintf("%s\n", line);
				break;
			}
		}
		if ((args.requirements & 1) != 0) {
			const uint64 chainOff = args.chain_va - chainBo->gpuVa;
			if (chainOff + 32 + 64 <= chainBo->size) {
				const uint32* payload = (const uint32*)(
					(uint8*)chainBo->cpu + chainOff + 32);
				cache_clean_invalidate((void*)payload, 64);
				char line[256];
				int pos = snprintf(line, sizeof(line), "mali: frag payload:");
				for (uint32 k = 0; k < 16 && pos < (int)sizeof(line); k++) {
					pos += snprintf(line + pos, sizeof(line) - pos,
						" %08" B_PRIx32, payload[k]);
				}
				dprintf("%s\n", line);
				const uint64 fbdTag = (uint64)payload[2]
					| ((uint64)payload[3] << 32);
				const uint64 fbd = fbdTag & ~(uint64)0x3f;
				for (uint32 i = 0; i < MALI_MAX_BOS && fbd != 0; i++) {
					mali_bo* bo = &client->bos[i];
					if (!bo->used || fbd < (uint32)bo->gpuVa)
						continue;
					const uint64 off = fbd - (uint32)bo->gpuVa;
					if (off + 128 > bo->size)
						continue;
					const uint32* words
						= (const uint32*)((uint8*)bo->cpu + off);
					cache_clean_invalidate((void*)words, 128);
					char line[256];
					int pos = snprintf(line, sizeof(line),
						"mali: fbd tag %#" B_PRIx64 " at %#" B_PRIx64 ":",
						(uint64)fbdTag, (uint64)fbd);
					for (uint32 k = 0;
							k < 32 && pos < (int)sizeof(line); k++) {
						pos += snprintf(line + pos, sizeof(line) - pos,
							" %08" B_PRIx32, words[k]);
					}
					dprintf("%s\n", line);
					break;
				}
			}
		}

		// On Midgard the tiler job's Draw descriptor carries the fragment
		// RSD; dump the draw/RSD/shader/texture state for the faulting
		// batch (the current tiler chain, or the last tiler chain for a
		// fragment submit), capped per client.
		if (client->faultDumps < 8) {
			client->faultDumps++;
			if ((args.requirements & 1) != 0)
				dump_chain_state(client, client->lastTilerChain);
			else
				dump_chain_state(client, args.chain_va);
		}

		// Find the descriptor that references the faulting address: a
		// capped scan of the client's CPU-mapped BOs for the value as a
		// tagged 64-bit pointer (Midgard ORs a first_tag into the low
		// bits, so compare with the low 4 bits masked).
		if (asAddress != 0) {
			if (client->faultScans < 16) {
				const uint32 scanIndex = ++client->faultScans;
				int shown = 0;
				uint32 scanned = 0;
				const uint64 wanted = asAddress & ~(uint64)0xF;
				for (uint32 i = 0; i < MALI_MAX_BOS && shown < 2; i++) {
					mali_bo* bo = &client->bos[i];
					if (!bo->used || bo->cpu == NULL
							|| bo->size > 8 * 1024 * 1024)
						continue;
					scanned++;
					uint8* base = (uint8*)bo->cpu;
					cache_clean_invalidate(base, bo->size);
					for (uint64 off = 0; off + 8 <= bo->size;
							off += 4) {
						uint64 value;
						memcpy(&value, base + off, sizeof(value));
						if ((value & ~(uint64)0xF) != wanted)
							continue;
						char line[256];
						int pos = snprintf(line, sizeof(line),
							"mali: scan %u %#" B_PRIx64
							" (tagged %#" B_PRIx64
							") held by BO %u va %#"
							B_PRIx64 " off %#" B_PRIx64 ":",
							scanIndex, (uint64)asAddress, value,
							bo->handle, bo->gpuVa, off);
						for (uint32 k = 0;
								k < 6 && pos < (int)sizeof(line); k++) {
							uint32 w;
							memcpy(&w, base + off + k * 4,
								sizeof(w));
							pos += snprintf(line + pos,
								sizeof(line) - pos,
								" %08" B_PRIx32, w);
						}
						dprintf("%s\n", line);
						shown++;
						break;
					}
				}
				if (shown == 0) {
					dprintf("mali: scan %u %#" B_PRIx64
						" not held (scanned %u BOs)\n",
						scanIndex, (uint64)asAddress, scanned);
				}
			}
		}

		// A faulting or stalled batch must not wedge the engine: hard-stop
		// the slot, then reset the engine and re-arm the address space
		// (the page tables stay in memory).
		reg_write(cookie->gpu, GPU_JS(slot) + JS_COMMAND_NEXT, JS_COMMAND_NOP);
		reg_write(cookie->gpu, GPU_JS(slot) + JS_COMMAND,
			JS_COMMAND_HARD_STOP);
		snooze(1000);
		const bool reset = reset_after_failure(cookie);
		dprintf("mali: engine reset after failed submit %s\n",
			reset ? "ok" : "failed");
		if (!reset)
			say(cookie, "submit: engine reset failed\n");
	}

	const status_t result = done ? B_OK : (error ? B_IO_ERROR : B_TIMED_OUT);
	if (done)
		cookie->lastSubmit = system_time();
	args.fence = create_fence(client, result);
	args.status = status;
	args.reserved = 0;

	user_memcpy(buffer, &args, sizeof(args));
	return result;
}


static status_t
abi_fence_wait(mali_client* client, void* buffer, size_t length)
{
	if (length != sizeof(struct mali_fence_wait))
		return B_BAD_VALUE;

	struct mali_fence_wait args;
	if (user_memcpy(&args, buffer, sizeof(args)) != B_OK)
		return B_BAD_ADDRESS;
	if (args.flags != 0)
		return B_BAD_VALUE;

	mali_fence* fence = find_fence(client, args.fence);
	if (fence == NULL)
		return B_BAD_VALUE;

	if (!fence->signalled) {
		const bigtime_t deadline = system_time() + args.timeout_ns / 1000;
		while (!fence->signalled) {
			if (system_time() >= deadline)
				return B_TIMED_OUT;
			snooze(100);
		}
	}

	memset(fence, 0, sizeof(*fence));
	return B_OK;
}


static status_t
init_device(void* _driverCookie, void** _cookie)
{
	*_cookie = _driverCookie;
	return B_OK;
}


static void
uninit_device(void* _cookie)
{
}


static status_t
open_device(void* deviceCookie, const char* path, int openMode, void** _cookie)
{
	mali_client* client = new(std::nothrow) mali_client;
	if (client == NULL)
		return B_NO_MEMORY;
	memset(client, 0, sizeof(*client));
	client->driver = (mali_cookie*)deviceCookie;
	client->nextBoHandle = 1;
	client->nextFenceHandle = 1;
	for (uint32 i = 0; i < MALI_MAX_BOS; i++)
		client->bos[i].area = -1;

	*_cookie = client;
	return B_OK;
}


static status_t
close_device(void* _cookie)
{
	return B_OK;
}


static status_t
free_device(void* _cookie)
{
	mali_client* client = (mali_client*)_cookie;
	mali_cookie* cookie = client->driver;

	mutex_lock(&cookie->lock);
	client_cleanup(client);
	mutex_unlock(&cookie->lock);

	delete client;
	return B_OK;
}


static status_t
read_device(void* _cookie, off_t position, void* buffer, size_t* _length)
{
	mali_client* client = (mali_client*)_cookie;
	mali_cookie* cookie = client->driver;

	mutex_lock(&cookie->lock);
	size_t length = *_length;
	if (position < 0 || (size_t)position >= cookie->reportLength) {
		*_length = 0;
		mutex_unlock(&cookie->lock);
		return B_OK;
	}

	size_t available = cookie->reportLength - (size_t)position;
	if (length > available)
		length = available;
	memcpy(buffer, cookie->report + position, length);
	*_length = length;
	mutex_unlock(&cookie->lock);
	return B_OK;
}


static void
execute_command(mali_cookie* cookie, char* command)
{
	if (strcmp(command, "on") == 0)
		run_p1(cookie, false);
	else if (strcmp(command, "p1") == 0)
		run_p1(cookie, true);
	else if (strcmp(command, "mmu") == 0)
		run_mmu(cookie);
	else if (strcmp(command, "job") == 0)
		run_job(cookie);
	else if (strcmp(command, "fault") == 0)
		run_fault(cookie);
	else if (strcmp(command, "off") == 0)
		run_off(cookie);
	else if (strcmp(command, "clk") == 0)
		report_gpu_clock(cookie);
	else if (strcmp(command, "gov") == 0) {
		say(cookie, "governor: %s, GPU %" B_PRId32 " mC, last submit %"
			B_PRId64 " ms ago\n", cookie->governorStarted
				? "running" : "not started", cookie->lastGpuTemp,
			(system_time() - cookie->lastSubmit) / 1000);
	} else if (strcmp(command, "busy") == 0) {
		// Bring-up aid: act as if a submit just happened, so the up policy
		// can be exercised without a GPU client.
		cookie->lastSubmit = system_time();
	}
	else if (strncmp(command, "clk", 3) == 0
			&& command[3] >= '0' && command[3] <= '9') {
		uint32 index = 0;
		for (const char* p = command + 3; *p >= '0' && *p <= '9'; p++)
			index = index * 10 + (*p - '0');
		select_gpu_opp(cookie, index);
	} else {
		cookie->reportLength = 0;
		say(cookie, "unknown command '%s'; use on, p1, mmu, job, fault"
			" or off\n", command);
	}
}


static status_t
write_device(void* _cookie, off_t position, const void* buffer,
	size_t* _length)
{
	mali_client* client = (mali_client*)_cookie;
	mali_cookie* cookie = client->driver;
	size_t length = *_length;
	*_length = length;

	mutex_lock(&cookie->lock);

	const char* text = (const char*)buffer;
	char command[32];
	size_t commandLength = 0;

	for (size_t i = 0; i < length; i++) {
		char c = text[i];
		if (c == '\n' || c == ' ' || c == '\t' || c == '\r') {
			if (commandLength == 0)
				continue;
			command[commandLength] = '\0';
			execute_command(cookie, command);
			commandLength = 0;
			continue;
		}

		if (commandLength < sizeof(command) - 1)
			command[commandLength++] = c;
	}

	if (commandLength > 0) {
		command[commandLength] = '\0';
		execute_command(cookie, command);
	}

	mutex_unlock(&cookie->lock);
	return B_OK;
}


static status_t
control_device(void* _cookie, uint32 op, void* buffer, size_t length)
{
	mali_client* client = (mali_client*)_cookie;
	mali_cookie* cookie = client->driver;

	status_t status;
	mutex_lock(&cookie->lock);
	switch (op) {
		case MALI_IOCTL_VERSION:
			status = abi_version(cookie, buffer, length);
			break;
		case MALI_IOCTL_VM_CREATE:
			status = abi_vm_create(cookie, buffer, length);
			break;
		case MALI_IOCTL_VM_DESTROY:
			status = abi_vm_destroy(cookie, buffer, length);
			break;
		case MALI_IOCTL_ALLOC:
			status = abi_alloc(client, buffer, length);
			break;
		case MALI_IOCTL_FREE:
			status = abi_free(client, buffer, length);
			break;
		case MALI_IOCTL_SYNC:
			status = abi_sync(client, buffer, length);
			break;
		case MALI_IOCTL_SUBMIT:
			status = abi_submit(client, buffer, length);
			break;
		case MALI_IOCTL_FENCE_WAIT:
			status = abi_fence_wait(client, buffer, length);
			break;
		default:
			status = B_BAD_VALUE;
			break;
	}
	mutex_unlock(&cookie->lock);
	return status;
}


static driver_module_info sMaliDriverModule = {
	{
		MALI_DRIVER_MODULE_NAME,
		0,
		NULL
	},
	supports_device,
	register_device,
	init_driver,
	uninit_driver,
	register_child_devices,
	NULL,	// rescan
	NULL,	// device removed
};


static device_module_info sMaliDeviceModule = {
	{
		MALI_DEVICE_MODULE_NAME,
		0,
		NULL
	},
	init_device,
	uninit_device,
	NULL,
	open_device,
	close_device,
	free_device,
	read_device,
	write_device,
	NULL,	// ioctl
	control_device,
	NULL,
	NULL
};


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};


module_info* modules[] = {
	(module_info*)&sMaliDriverModule,
	(module_info*)&sMaliDeviceModule,
	NULL
};
