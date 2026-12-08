/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * One-shot network time sync for the boot sequence. The Time preflet stores
 * its network settings in a BMessage; this tool honours "synchronize at boot"
 * and the server list, performs a plain SNTP exchange and sets the system
 * clock. The kernel's RTC driver (rk808) stores the clock on power-off, so a
 * successful sync also makes the next boot correct.
 */

#include <Message.h>
#include <File.h>
#include <FindDirectory.h>
#include <Path.h>

#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <OS.h>

#include <arpa/inet.h>


#define NTP_PORT 123
#define NTP_PACKET_SIZE 48
#define NTP_UNIX_OFFSET 2208988800u


static void
default_settings(BMessage& settings)
{
	settings.AddString("server", "pool.ntp.org");
	settings.AddString("server", "time.nist.gov");
	settings.AddBool("synchronize at boot", true);
	settings.AddBool("try all servers", true);
	settings.AddInt32("default server", 0);
}


static void
load_settings(BMessage& settings)
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK) {
		default_settings(settings);
		return;
	}
	path.Append("networktime settings");

	BFile file(path.Path(), B_READ_ONLY);
	if (file.InitCheck() != B_OK || settings.Unflatten(&file) != B_OK
			|| settings.HasString("server") == false) {
		settings.MakeEmpty();
		default_settings(settings);
	}
}


static double
timestamp(uint32 seconds, uint32 fraction)
{
	// NTP counts from 1900; the local clock counts from 1970.
	return (double)seconds - (double)NTP_UNIX_OFFSET
		+ (double)fraction / 4294967296.0;
}


/*!	One SNTP exchange. Returns the offset to add to the local clock, in
	seconds, or a negative error value.
*/
static status_t
query_server(const char* server, double* _offset)
{
	struct addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_DGRAM;

	char port[8];
	snprintf(port, sizeof(port), "%d", NTP_PORT);
	struct addrinfo* result = NULL;
	if (getaddrinfo(server, port, &hints, &result) != 0 || result == NULL)
		return B_NAME_NOT_FOUND;

	int fd = socket(result->ai_family, result->ai_socktype, 0);
	if (fd < 0) {
		freeaddrinfo(result);
		return B_ERROR;
	}

	struct timeval timeout = { 3, 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

	uint8 request[NTP_PACKET_SIZE] = { 0 };
	request[0] = 0x1b;	// LI 0, version 3, client mode

	struct timeval t1;
	gettimeofday(&t1, NULL);

	status_t status = B_ERROR;
	if (sendto(fd, request, sizeof(request), 0, result->ai_addr,
			result->ai_addrlen) >= 0) {
		uint8 reply[NTP_PACKET_SIZE];
		ssize_t length = recv(fd, reply, sizeof(reply), 0);
		struct timeval t4;
		gettimeofday(&t4, NULL);
		if (length >= (ssize_t)sizeof(reply) && (reply[0] & 7) == 4
				&& reply[1] >= 1 && reply[1] <= 15) {
			uint32 receiveSec;
			uint32 receiveFrac;
			uint32 transmitSec;
			uint32 transmitFrac;
			memcpy(&receiveSec, reply + 32, 4);
			memcpy(&receiveFrac, reply + 36, 4);
			memcpy(&transmitSec, reply + 40, 4);
			memcpy(&transmitFrac, reply + 44, 4);
			if (transmitSec != 0) {
				const double t2 = timestamp(ntohl(receiveSec),
					ntohl(receiveFrac));
				const double t3 = timestamp(ntohl(transmitSec),
					ntohl(transmitFrac));
				const double clientReceive =
					(double)t4.tv_sec + t4.tv_usec / 1000000.0;
				const double offset = ((t2 - (t1.tv_sec
					+ t1.tv_usec / 1000000.0)) + (t3 - clientReceive))
					/ 2.0;
				*_offset = offset;
				status = B_OK;
			}
		}
	}

	close(fd);
	freeaddrinfo(result);
	return status;
}


static void
write_stamp(const char* text)
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return;
	path.Append("network_time.last");
	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() != B_OK)
		return;
	file.Write(text, strlen(text));
}


static status_t
sync_once(const char* server, bool force)
{
	double offset;
	status_t status = query_server(server, &offset);
	if (status != B_OK) {
		printf("network_time_sync: %s: no usable reply\n", server);
		write_stamp("failed: no usable reply");
		return status;
	}

	// A plausible sync is seconds, not decades: refuse an offset that would
	// mean a protocol or epoch error (the first version set the clock to 2096).
	if (!force && (offset < -86400.0 * 366.0 || offset > 86400.0 * 366.0)) {
		printf("network_time_sync: %s: implausible offset %.0f s, refused\n",
			server, offset);
		return B_BAD_DATA;
	}

	struct timeval now;
	gettimeofday(&now, NULL);
	double corrected = now.tv_sec + now.tv_usec / 1000000.0 + offset;
	set_real_time_clock_usecs((bigtime_t)(corrected * 1000000.0));

	printf("network_time_sync: synced to %s, offset %.3f s\n", server,
		offset);
	char stamp[160];
	snprintf(stamp, sizeof(stamp), "synced %s offset %.3f s", server,
		offset);
	write_stamp(stamp);
	return B_OK;
}


/*!	Try the configured servers until one syncs or the window expires. The
	boot job runs before DHCP has finished, so the first attempts usually
	fail; waiting here is simpler and more reliable than a launch condition.
*/
static status_t
sync_with_retries(const BMessage& settings, bool force, int maxSeconds)
{
	const bigtime_t deadline = system_time() + (bigtime_t)maxSeconds
		* 1000000;

	for (;;) {
		status_t status = B_ERROR;

		const char* server = NULL;
		int32 defaultIndex = 0;
		settings.FindInt32("default server", &defaultIndex);
		settings.FindString("server", defaultIndex, &server);

		bool tryAll = true;
		settings.FindBool("try all servers", &tryAll);

		if (server != NULL)
			status = sync_once(server, force);
		if (status != B_OK && tryAll) {
			for (int32 i = 0; settings.FindString("server", i, &server)
					== B_OK; i++) {
				if (i == defaultIndex)
					continue;
				if (sync_once(server, force) == B_OK)
					return B_OK;
			}
		} else if (status == B_OK)
			return B_OK;

		if (system_time() >= deadline) {
			write_stamp("failed: no usable reply within the retry window");
			return B_ERROR;
		}
		sleep(5);
	}
}


int
main(int argc, char** argv)
{
	const char* forcedServer = argc > 1 ? argv[1] : NULL;
	const bool force = argc > 2 && strcmp(argv[2], "--force") == 0;

	BMessage settings;
	load_settings(settings);

	if (forcedServer == NULL) {
		bool synchronize = true;
		settings.FindBool("synchronize at boot", &synchronize);
		if (!synchronize) {
			printf("network_time_sync: disabled by the Time settings\n");
			return 0;
		}
	}

	const char* defaultServer = NULL;
	int32 defaultIndex = 0;
	settings.FindInt32("default server", &defaultIndex);
	settings.FindString("server", defaultIndex, &defaultServer);

	bool tryAll = true;
	settings.FindBool("try all servers", &tryAll);

	if (forcedServer != NULL) {
		if (sync_once(forcedServer, force) == B_OK)
			return 0;
		return 1;
	}

	(void)defaultServer;
	(void)defaultIndex;
	(void)tryAll;
	return sync_with_retries(settings, force, 300) == B_OK ? 0 : 1;
}
