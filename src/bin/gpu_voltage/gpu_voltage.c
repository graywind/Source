/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * Print or set the GPU supply voltage from /dev/power/gpu_voltage.
 */

#include <gpu_voltage.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>


int
main(int argc, char** argv)
{
	int fd = open("/dev/power/gpu_voltage", O_RDWR);
	if (fd < 0) {
		perror("open /dev/power/gpu_voltage");
		return 1;
	}

	if (argc > 1) {
		int32 microvolts = (int32)strtol(argv[1], NULL, 10);
		if (ioctl(fd, GPU_VOLTAGE_IOCTL_SET, &microvolts,
				sizeof(microvolts)) < 0) {
			perror("set gpu voltage");
			close(fd);
			return 1;
		}
	}

	int32 microvolts = 0;
	if (ioctl(fd, GPU_VOLTAGE_IOCTL_GET, &microvolts,
			sizeof(microvolts)) < 0) {
		perror("get gpu voltage");
		close(fd);
		return 1;
	}

	printf("vdd_gpu: %" B_PRId32 " uV\n", microvolts);
	close(fd);
	return 0;
}
