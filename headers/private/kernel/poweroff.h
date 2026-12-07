/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _POWEROFF_H
#define _POWEROFF_H


#include <SupportDefs.h>


/*!	Platform power-off handlers.

	A driver that can cut the system power registers a handler here. When
	the system is shut down (not rebooted), the kernel calls the registered
	handlers after syncing and before the architecture's own power-off path,
	most recently registered first. A handler either cuts power (it does not
	return) or returns a status; a returned handler is treated as failed and
	the remaining handlers, then the architecture path, are tried.
*/
typedef status_t (*poweroff_handler)(void* cookie);

status_t register_poweroff_handler(poweroff_handler handler, void* cookie);
status_t unregister_poweroff_handler(poweroff_handler handler);


#endif	/* _POWEROFF_H */
