/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Get or set the panel backlight brightness through /dev/power/backlight.
 */

#include <backlight.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>


int
main(int argc, char** argv)
{
	int fd = open("/dev/power/backlight", O_RDWR);
	if (fd < 0) {
		perror("open /dev/power/backlight");
		return 1;
	}

	int32 brightness = 0;
	if (argc > 1) {
		brightness = atoi(argv[1]);
		if (ioctl(fd, BACKLIGHT_IOCTL_SET_BRIGHTNESS, &brightness, sizeof(brightness)) < 0) {
			perror("set brightness");
			close(fd);
			return 1;
		}
	}

	if (ioctl(fd, BACKLIGHT_IOCTL_GET_BRIGHTNESS, &brightness, sizeof(brightness)) < 0) {
		perror("get brightness");
		close(fd);
		return 1;
	}

	printf("%" B_PRId32 "%%\n", brightness);
	close(fd);
	return 0;
}
