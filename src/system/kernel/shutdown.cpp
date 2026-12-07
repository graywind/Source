/*
 * Copyright 2009, Olivier Coursière. All rights reserved.
 * Copyright 2004, Axel Dörfler, axeld@pinc-software.de. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include <kernel.h>
#include <poweroff.h>
#include <syscalls.h>

#include <lock.h>
#include <util/AutoLock.h>


#define MAX_POWEROFF_HANDLERS 8

static poweroff_handler sPoweroffHandlers[MAX_POWEROFF_HANDLERS];
static void* sPoweroffCookies[MAX_POWEROFF_HANDLERS];
static spinlock sPoweroffLock = B_SPINLOCK_INITIALIZER;


status_t
register_poweroff_handler(poweroff_handler handler, void* cookie)
{
	if (handler == NULL)
		return B_BAD_VALUE;

	SpinLocker locker(sPoweroffLock);
	for (int32 i = 0; i < MAX_POWEROFF_HANDLERS; i++) {
		if (sPoweroffHandlers[i] == handler) {
			sPoweroffCookies[i] = cookie;
			return B_OK;
		}
		if (sPoweroffHandlers[i] == NULL) {
			sPoweroffCookies[i] = cookie;
			sPoweroffHandlers[i] = handler;
			return B_OK;
		}
	}

	return B_NO_MEMORY;
}


status_t
unregister_poweroff_handler(poweroff_handler handler)
{
	SpinLocker locker(sPoweroffLock);
	for (int32 i = 0; i < MAX_POWEROFF_HANDLERS; i++) {
		if (sPoweroffHandlers[i] == handler) {
			sPoweroffHandlers[i] = NULL;
			sPoweroffCookies[i] = NULL;
			return B_OK;
		}
	}

	return B_ENTRY_NOT_FOUND;
}


static void
call_poweroff_handlers()
{
	// Most recently registered first, as the BSDs do. Copy the list while
	// holding the lock: the handlers may take mutexes of their own.
	poweroff_handler handlers[MAX_POWEROFF_HANDLERS];
	void* cookies[MAX_POWEROFF_HANDLERS];
	int32 count = 0;

	{
		SpinLocker locker(sPoweroffLock);
		for (int32 i = MAX_POWEROFF_HANDLERS - 1; i >= 0; i--) {
			if (sPoweroffHandlers[i] != NULL) {
				handlers[count] = sPoweroffHandlers[i];
				cookies[count] = sPoweroffCookies[i];
				count++;
			}
		}
	}

	for (int32 i = 0; i < count; i++) {
		// A handler that cuts power does not return; one that returns has
		// failed and the next one, then the architecture path, is tried.
		handlers[i](cookies[i]);
	}
}


status_t
system_shutdown(bool reboot)
{
	int32 cookie = 0;
	team_info info;
	
	gKernelShutdown = true;
	
	// Now shutdown all system services!
	// TODO: Once we are sure we can shutdown the system on all hardware
	// checking reboot may not be necessary anymore.
	if (reboot) {
		while (get_next_team_info(&cookie, &info) == B_OK) {
			if (info.team == B_SYSTEM_TEAM)
				continue;
			kill_team(info.team);
		}
	}
	
	sync();

	if (!reboot)
		call_poweroff_handlers();

	return arch_cpu_shutdown(reboot);
}


//	#pragma mark -


status_t
_user_shutdown(bool reboot)
{
	if (geteuid() != 0)
		return B_NOT_ALLOWED;
	return system_shutdown(reboot);
}

