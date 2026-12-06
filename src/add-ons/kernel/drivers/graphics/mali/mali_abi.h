/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Private v0 ioctl ABI for the RenkuOS Mali-T860 driver. This is a spike
 * interface: it is versioned and documented, but it is not yet a stable
 * interface. See ADR 0008 and the GPU bring-up handoff.
 */
#ifndef MALI_ABI_H
#define MALI_ABI_H

#include <OS.h>
#include <SupportDefs.h>


#define MALI_ABI_MAJOR		0
#define MALI_ABI_MINOR		6

#define MALI_ABI_MAGIC		0x4d414c49u		/* 'MALI' */

enum {
	MALI_IOCTL_VERSION = MALI_ABI_MAGIC,
	MALI_IOCTL_VM_CREATE,
	MALI_IOCTL_VM_DESTROY,
	MALI_IOCTL_ALLOC,
	MALI_IOCTL_FREE,
	MALI_IOCTL_SYNC,
	MALI_IOCTL_SUBMIT,
	MALI_IOCTL_FENCE_WAIT
};

/* Buffer object flags. Unknown bits are rejected. */
#define MALI_BO_CPU_READ	(1u << 0)
#define MALI_BO_CPU_WRITE	(1u << 1)
#define MALI_BO_GPU_READ	(1u << 2)
#define MALI_BO_GPU_WRITE	(1u << 3)
#define MALI_BO_CACHED		(1u << 4)
#define MALI_BO_EXEC		(1u << 5)	/* GPU may execute code from it */
/* The caller's clone mapping is owned by the driver: FREE deletes it.
 * MALI_BO_NO_CPU_MAP skips creating it at all (GPU-only buffers). */
#define MALI_BO_NO_CPU_MAP	(1u << 6)	/* do not clone into the caller */
#define MALI_BO_ALL_FLAGS	(MALI_BO_CPU_READ | MALI_BO_CPU_WRITE \
								| MALI_BO_GPU_READ | MALI_BO_GPU_WRITE \
								| MALI_BO_CACHED | MALI_BO_EXEC \
								| MALI_BO_NO_CPU_MAP)

/* Device capabilities. */
#define MALI_CAP_PAGE_BACKED	(1u << 0)
#define MALI_CAP_SYNC_RANGE	(1u << 1)
#define MALI_CAP_SUBMIT		(1u << 2)

/* Sync flags: clean before the GPU reads, invalidate after it writes. */
#define MALI_SYNC_TO_DEVICE	(1u << 0)
#define MALI_SYNC_FROM_DEVICE	(1u << 1)
#define MALI_SYNC_BOTH		(MALI_SYNC_TO_DEVICE | MALI_SYNC_FROM_DEVICE)
#define MALI_SYNC_ALL_FLAGS	(MALI_SYNC_BOTH)

/* All ioctls copy this header first; both sides must agree on the version. */
struct mali_abi_version {
	uint32	major;			/* in/out: MALI_ABI_MAJOR */
	uint32	minor;			/* out */
	uint32	gpu_id;
	uint32	caps;
	uint64	max_bo_size;
	uint64	va_base;
	uint64	va_size;
	uint32	max_bo_count;
	uint32	reserved[3];
};

struct mali_vm_create {
	uint32	flags;			/* in: must be 0 */
	uint32	handle;			/* out */
	uint32	reserved[2];
};

struct mali_vm_destroy {
	uint32	handle;
	uint32	reserved[3];
};

struct mali_bo_alloc {
	uint64	size;			/* in: rounded up to a page */
	uint32	flags;			/* in: MALI_BO_* */
	uint32	vm;				/* in: VM handle */
	uint32	handle;			/* out */
	uint32	reserved0;
	uint64	gpu_va;			/* out */
	uint64	map_address;	/* out: cloned area address */
	uint64	map_size;		/* out */
	area_id	map_area;		/* out: cloned area id */
	uint32	reserved[3];
};

struct mali_bo_free {
	uint32	handle;
	uint32	reserved[3];
};

struct mali_bo_sync {
	uint32	handle;
	uint32	flags;			/* MALI_SYNC_* */
	uint64	offset;
	uint64	size;			/* 0 = to the end of the BO */
	uint32	reserved[2];
};

struct mali_submit {
	uint32	vm;				/* in: VM handle */
	uint32	flags;			/* in: must be 0 */
	uint64	chain_va;		/* in: 64-byte aligned GPU VA in a BO */
	uint64	timeout_ns;		/* in: 0 = default */
	uint32	fence;			/* out */
	uint32	status;			/* out: job status register */
	uint32	requirements;	/* in: PANFROST_JD_REQ_* bits; bit 0 = fragment */
	uint32	reserved;
};

struct mali_fence_wait {
	uint32	fence;			/* in: fence handle; consumed on success */
	uint32	flags;			/* in: must be 0 */
	uint64	timeout_ns;
	uint32	reserved[2];
};

#endif	/* MALI_ABI_H */
