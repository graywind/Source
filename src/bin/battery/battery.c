/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Print the battery voltage and state of charge from /dev/power/battery.
 */

#include <battery.h>

#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>


int
main(int argc, char** argv)
{
	int fd = open("/dev/power/battery", O_RDONLY);
	if (fd < 0) {
		perror("open /dev/power/battery");
		return 1;
	}

	battery_info info = { 0 };
	if (ioctl(fd, BATTERY_IOCTL_GET_INFO, &info, sizeof(info)) < 0) {
		perror("get battery info");
		close(fd);
		return 1;
	}

	printf("Battery: %" B_PRIu32 " mV, %" B_PRIu32 "%% (gauge %#04"
		B_PRIx32 ", raw %#06" B_PRIx32 "), %s\n", info.millivolts,
		info.percent, info.version, info.raw,
		(info.flags & BATTERY_FLAG_DC_PRESENT) != 0
			? "on DC" : "on battery");
	close(fd);
	return 0;
}
