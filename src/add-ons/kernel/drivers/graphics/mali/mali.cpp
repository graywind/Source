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
#include <string.h>

#include <bus/FDT.h>
#include <KernelExport.h>
#include <device_manager.h>
#include <vm/vm.h>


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
#define GPU_CMD					0x30
#define GPU_STATUS				0x34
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

// CRU registers (main CRU, not PMUCRU).
#define CRU_CLKSEL_CON(n)		(0x100 + (n) * 4)
#define CRU_CLKGATE_CON(n)		(0x300 + (n) * 4)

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


struct mali_cookie {
	volatile uint32*	gpu;
	volatile uint32*	cru;
	volatile uint32*	pmu;
	area_id				gpuArea;
	area_id				cruArea;
	area_id				pmuArea;
	device_node*		node;

	bool				saved;
	uint32				clksel13;
	uint32				clkgate13;
	uint32				clkgate30;
	uint32				pwrdnCon;
	uint32				idleReq;
	bool				poweredByUs;
	bool				clocksEnabledByUs;

	char				report[2048];
	size_t				reportLength;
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
	return true;
}


static void
set_gpu_clock(mali_cookie* cookie, uint32 mux, uint32 divider)
{
	// bits 7:5 select the parent, bits 4:0 are divider - 1
	uint32 value = (mux << 5) | (divider - 1);
	reg_write(cookie->cru, CRU_CLKSEL_CON(13), value | (0xffu << 16));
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


static void
run_p1(mali_cookie* cookie, bool full)
{
	cookie->reportLength = 0;

	if (!power_on(cookie)) {
		say(cookie, "P1 stopped: GPU power domain did not come up\n");
		return;
	}
	if (!identify(cookie)) {
		say(cookie, "P1 stopped: GPU_ID mismatch\n");
		return;
	}
	if (!full)
		return;

	if (!soft_reset(cookie)) {
		say(cookie, "P1 stopped: reset failed\n");
		return;
	}
	// Power the units before the configuration writes; the reference applies
	// the revision quirks after the units are up, and on this unit the config
	// registers read back zero if written while they are down.
	power_units(cookie);
	configure(cookie);
	say(cookie, "P1 done; GPU left powered and clocked\n");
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
	cookie->node = node;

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


//	#pragma mark - device module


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
open_device(void* driverCookie, const char* path, int openMode, void** _cookie)
{
	*_cookie = driverCookie;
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
	return B_OK;
}


static status_t
read_device(void* _cookie, off_t position, void* buffer, size_t* _length)
{
	mali_cookie* cookie = (mali_cookie*)_cookie;

	size_t length = *_length;
	if (position < 0 || (size_t)position >= cookie->reportLength) {
		*_length = 0;
		return B_OK;
	}

	size_t available = cookie->reportLength - (size_t)position;
	if (length > available)
		length = available;
	memcpy(buffer, cookie->report + position, length);
	*_length = length;
	return B_OK;
}


static void
execute_command(mali_cookie* cookie, char* command)
{
	if (strcmp(command, "on") == 0)
		run_p1(cookie, false);
	else if (strcmp(command, "p1") == 0)
		run_p1(cookie, true);
	else if (strcmp(command, "off") == 0)
		run_off(cookie);
	else {
		cookie->reportLength = 0;
		say(cookie, "unknown command '%s'; use on, p1 or off\n", command);
	}
}


static status_t
write_device(void* _cookie, off_t position, const void* buffer,
	size_t* _length)
{
	mali_cookie* cookie = (mali_cookie*)_cookie;
	size_t length = *_length;
	*_length = length;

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

	return B_OK;
}


static status_t
control_device(void* _cookie, uint32 op, void* buffer, size_t length)
{
	return B_BAD_VALUE;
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
