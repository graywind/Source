/* SPDX-License-Identifier: MIT */
/*
 * FreeBSD's kernel <sys/unistd.h> declares the system call entry points and
 * the uiomove()/copyin() family. Drivers that include it for those
 * declarations get them from other compat headers here, and the imported
 * code does not use the system call entry points at all.
 *
 * Kept as an empty header so FreeBSD sources that include it can be imported
 * without editing them.
 */
#ifndef _COMPAT_SYS_UNISTD_H_
#define _COMPAT_SYS_UNISTD_H_

#endif	/* _COMPAT_SYS_UNISTD_H_ */
