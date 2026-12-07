/*
 * Copyright 2006-2015, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */


#include "Services.h"

#include <new>

#include <errno.h>
#include <netinet/in.h>
#include <spawn.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <Autolock.h>
#include <AutoDeleter.h>
#include <NetworkAddress.h>
#include <NetworkSettings.h>

#include <NetServer.h>


using namespace std;
using namespace BNetworkKit;


struct service_connection {
	struct service* owner;
	int		socket;
	BNetworkServiceAddressSettings address;

	//service_connection() : owner(NULL), socket(-1) {}

	int Family() const { return address.Family(); }
	int Protocol() const { return address.Protocol(); }
	int Type() const { return address.Type(); }
	const BNetworkAddress& Address() const { return address.Address(); }

	bool operator==(const struct service_connection& other) const;
};

typedef std::vector<service_connection> ConnectionList;
typedef std::vector<std::string> StringList;

struct service {
	std::string		name;
	StringList		arguments;
	uid_t			user;
	gid_t			group;
	ConnectionList	connections;
	uint32			update;
	bool			stand_alone;
	pid_t			process;
	uint32			watch_token;

	~service();
	bool operator!=(const struct service& other) const;
	bool operator==(const struct service& other) const;
};


struct service_watch {
	Services*	services;
	std::string	name;
	uint32		token;
	pid_t		process;
};


//	#pragma mark -


bool
service_connection::operator==(const struct service_connection& other) const
{
	return address == other.address;
}


//	#pragma mark -


service::~service()
{
	// close all open sockets
	ConnectionList::const_iterator iterator = connections.begin();
	for (; iterator != connections.end(); iterator++) {
		const service_connection& connection = *iterator;

		close(connection.socket);
	}
}


bool
service::operator!=(const struct service& other) const
{
	return !(*this == other);
}


bool
service::operator==(const struct service& other) const
{
	if (name != other.name
		|| arguments.size() != other.arguments.size()
		|| connections.size() != other.connections.size()
		|| stand_alone != other.stand_alone)
		return false;

	// Compare arguments

	for(size_t i = 0; i < arguments.size(); i++) {
		if (arguments[i] != other.arguments[i])
			return false;
	}

	// Compare connections

	ConnectionList::const_iterator iterator = connections.begin();
	for (; iterator != connections.end(); iterator++) {
		const service_connection& connection = *iterator;

		// Find address in other addresses

		ConnectionList::const_iterator otherIterator
			= other.connections.begin();
		for (; otherIterator != other.connections.end(); otherIterator++) {
			if (connection == *otherIterator)
				break;
		}

		if (otherIterator == other.connections.end())
			return false;
	}

	return true;
}


//	#pragma mark -


Services::Services(const BMessage& services)
	:
	fListener(-1),
	fNextWatchToken(0),
	fQuitting(false),
	fUpdate(0),
	fMaxSocket(0)
{
	// setup pipe to communicate with the listener thread - as the listener
	// blocks on select(), we need a mechanism to interrupt it
	if (pipe(&fReadPipe) < 0) {
		fReadPipe = -1;
		return;
	}

	fcntl(fReadPipe, F_SETFD, FD_CLOEXEC);
	fcntl(fWritePipe, F_SETFD, FD_CLOEXEC);

	FD_ZERO(&fSet);
	FD_SET(fReadPipe, &fSet);

	fMinSocket = fWritePipe + 1;
	fMaxSocket = fWritePipe + 1;

	_Update(services);

	fListener = spawn_thread(_Listener, "services listener", B_NORMAL_PRIORITY,
		this);
	if (fListener >= B_OK)
		resume_thread(fListener);
}


Services::~Services()
{
	{
		BAutolock locker(fLock);
		fQuitting = true;
	}

	wait_for_thread(fListener, NULL);

	close(fReadPipe);
	close(fWritePipe);

	// stop all services

	{
		BAutolock locker(fLock);
		while (!fNameMap.empty()) {
			_StopService(fNameMap.begin()->second);
		}
	}

	// The watchers exit once they see fQuitting, but they can be blocked on
	// a child that has not terminated yet; stopping the services above sends
	// it the SIGTERM that ends that wait.
	for (size_t i = 0; i < fWatchers.size(); i++)
		wait_for_thread(fWatchers[i], NULL);
}


status_t
Services::InitCheck() const
{
	return fListener >= B_OK ? B_OK : fListener;
}


void
Services::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgUpdateServices:
			_Update(*message);
			break;

		case kMsgIsServiceRunning:
		{
			const char* name = message->GetString("name");
			if (name == NULL)
				break;

			BMessage reply(B_REPLY);
			reply.AddString("name", name);
			reply.AddBool("running", fNameMap.find(name) != fNameMap.end());
			message->SendReply(&reply);
			break;
		}

		default:
			BHandler::MessageReceived(message);
	}
}


void
Services::_NotifyListener(bool quit)
{
	write(fWritePipe, quit ? "q" : "u", 1);
}


void
Services::_UpdateMinMaxSocket(int socket)
{
	if (socket >= fMaxSocket)
		fMaxSocket = socket + 1;
	if (socket < fMinSocket)
		fMinSocket = socket;
}


status_t
Services::_StartService(struct service& service)
{
	if (service.stand_alone && service.process == -1) {
		// A failed launch is not fatal: on a freshly flashed image the
		// service can exit (or not exist yet) until package activation has
		// finished, so the watcher retries it with a bounded backoff.
		_LaunchService(service, -1);

		// add service
		fNameMap[service.name] = &service;
		service.update = fUpdate;
		_StartWatcher(service);
		return B_OK;
	}

	// create socket

	bool failed = false;
	ConnectionList::iterator iterator = service.connections.begin();
	for (; iterator != service.connections.end(); iterator++) {
		service_connection& connection = *iterator;

		connection.socket = socket(connection.Family(),
			connection.Type(), connection.Protocol());
		if (connection.socket < 0
			|| bind(connection.socket, connection.Address(),
				connection.Address().Length()) < 0
			|| fcntl(connection.socket, F_SETFD, FD_CLOEXEC) < 0) {
			failed = true;
			break;
		}

		if (connection.Type() == SOCK_STREAM
			&& listen(connection.socket, 50) < 0) {
			failed = true;
			break;
		}
	}

	if (failed) {
		// open sockets will be closed when the service is deleted
		return errno;
	}

	// add service to maps and activate it

	fNameMap[service.name] = &service;
	service.update = fUpdate;

	iterator = service.connections.begin();
	for (; iterator != service.connections.end(); iterator++) {
		service_connection& connection = *iterator;

		fSocketMap[connection.socket] = &connection;
		_UpdateMinMaxSocket(connection.socket);
		FD_SET(connection.socket, &fSet);
	}

	_NotifyListener();
	printf("Starting service '%s'\n", service.name.c_str());
	return B_OK;
}


status_t
Services::_StopService(struct service* service)
{
	printf("Stop service '%s'\n", service->name.c_str());

	// remove service from maps
	{
		ServiceNameMap::iterator iterator = fNameMap.find(service->name);
		if (iterator != fNameMap.end())
			fNameMap.erase(iterator);
	}

	if (!service->stand_alone) {
		ConnectionList::const_iterator iterator = service->connections.begin();
		for (; iterator != service->connections.end(); iterator++) {
			const service_connection& connection = *iterator;

			ServiceSocketMap::iterator socketIterator
				= fSocketMap.find(connection.socket);
			if (socketIterator != fSocketMap.end())
				fSocketMap.erase(socketIterator);

			close(connection.socket);
			FD_CLR(connection.socket, &fSet);
		}
	}

	// Shutdown the running server, if any
	if (service->process != -1) {
		printf("  Sending SIGTERM to process %" B_PRId32 "\n", service->process);
		kill(-service->process, SIGTERM);
	}

	delete service;
	return B_OK;
}


status_t
Services::_ToService(const BMessage& message, struct service*& service)
{
	BNetworkServiceSettings settings(message);
	status_t status = settings.InitCheck();
	if (status != B_OK)
		return status;
	if (!settings.IsEnabled())
		return B_NAME_NOT_FOUND;

	service = new (std::nothrow) ::service;
	if (service == NULL)
		return B_NO_MEMORY;

	service->name = settings.Name();
	service->stand_alone = settings.IsStandAlone();
	service->process = -1;
	service->watch_token = 0;

	// Copy launch arguments
	for (int32 i = 0; i < settings.CountArguments(); i++)
		service->arguments.push_back(settings.ArgumentAt(i));

	// Copy addresses to listen to
	for (int32 i = 0; i < settings.CountAddresses(); i++) {
		const BNetworkServiceAddressSettings& address = settings.AddressAt(i);
		service_connection connection;
		connection.owner = service;
		connection.socket = -1;
		connection.address = address;

		service->connections.push_back(connection);
	}

	return B_OK;
}


void
Services::_Update(const BMessage& services)
{
	BAutolock locker(fLock);
	fUpdate++;

	BMessage message;
	for (int32 index = 0; services.FindMessage("service", index,
			&message) == B_OK; index++) {
		struct service* service;
		if (_ToService(message, service) != B_OK)
			continue;

		ServiceNameMap::iterator iterator = fNameMap.find(service->name);
		if (iterator == fNameMap.end()) {
			// this service does not exist yet, start it
			printf("New service %s\n", service->name.c_str());
			_StartService(*service);
		} else {
			// this service does already exist - check for any changes

			if (*service != *iterator->second) {
				printf("Restart service %s\n", service->name.c_str());
				_StopService(iterator->second);
				_StartService(*service);
			} else
				iterator->second->update = fUpdate;
		}
	}

	// stop all services that are not part of the update message

	ServiceNameMap::iterator iterator = fNameMap.begin();
	while (iterator != fNameMap.end()) {
		struct service* service = iterator->second;
		iterator++;

		if (service->update != fUpdate) {
			// this service has to be removed
			_StopService(service);
		}
	}
}


status_t
Services::_LaunchService(struct service& service, int socket)
{
	printf("Launch service: %s\n", service.arguments[0].c_str());

	if (socket != -1 && fcntl(socket, F_SETFD, 0) < 0) {
		// could not clear FD_CLOEXEC on socket
		return errno;
	}

	posix_spawnattr_t attr;
	status_t status = posix_spawnattr_init(&attr);
	if (status != 0)
		return status;
	CObjectDeleter<posix_spawnattr_t, int, posix_spawnattr_destroy>
		attrDeleter(&attr);

	posix_spawn_file_actions_t fileActions;
	status = posix_spawn_file_actions_init(&fileActions);
	if (status != 0)
		return status;
	CObjectDeleter<posix_spawn_file_actions_t, int, posix_spawn_file_actions_destroy>
		actionsDeleter(&fileActions);

	// make sure the child has its own session, and doesn't accidentally quit
	// the net_server
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);

	// replace standard input/output in the child
	posix_spawn_file_actions_adddup2(&fileActions, socket, STDIN_FILENO);
	posix_spawn_file_actions_adddup2(&fileActions, socket, STDOUT_FILENO);
	posix_spawn_file_actions_adddup2(&fileActions, socket, STDERR_FILENO);
	posix_spawn_file_actions_addclose(&fileActions, socket);

	// build argument array
	const char** args = (const char**)malloc(
		(service.arguments.size() + 1) * sizeof(char*));
	if (args == NULL)
		return ENOMEM;
	MemoryDeleter argsDeleter(args);

	for (size_t i = 0; i < service.arguments.size(); i++)
		args[i] = service.arguments[i].c_str();
	args[service.arguments.size()] = NULL;

	// spawn
	pid_t child;
	status = posix_spawn(&child, service.arguments[0].c_str(),
		&fileActions, &attr, (char* const*)args, NULL);

	if (status != 0 || child < 0) {
		fprintf(stderr, "Could not start service %s\n",
			service.name.c_str());
	} else if (service.stand_alone)
		service.process = child;

	// the server does not need the socket anymore
	if (socket != -1)
		close(socket);

	return B_OK;
}


void
Services::_StartWatcher(struct service& service)
{
	service.watch_token = ++fNextWatchToken;

	struct service_watch* watch = new (std::nothrow) service_watch;
	if (watch == NULL)
		return;

	watch->services = this;
	watch->name = service.name;
	watch->token = service.watch_token;
	watch->process = service.process;

	thread_id thread = spawn_thread(_WatchService, "service watcher",
		B_LOW_PRIORITY, watch);
	if (thread < B_OK) {
		delete watch;
		return;
	}

	fWatchers.push_back(thread);
	resume_thread(thread);
}


struct service*
Services::_FindWatchedService(const struct service_watch& watch)
{
	ServiceNameMap::iterator iterator = fNameMap.find(watch.name);
	if (iterator == fNameMap.end()
		|| iterator->second->watch_token != watch.token)
		return NULL;

	return iterator->second;
}


/*static*/ status_t
Services::_WatchService(void* _watch)
{
	struct service_watch* watch = (struct service_watch*)_watch;
	Services* self = watch->services;
	status_t status = self->_WatchService(watch);
	delete watch;
	return status;
}


status_t
Services::_WatchService(struct service_watch* watch)
{
	// Supervise a stand-alone service: when it exits, restart it with a
	// bounded exponential backoff. A service that ran for a while before
	// exiting gets a fresh budget; one that keeps exiting is given up on so
	// that a broken service cannot loop forever.
	static const int32 kMaxRetries = 12;
	static const bigtime_t kMaxDelay = 60 * 1000000LL;
	static const bigtime_t kStableTime = 60 * 1000000LL;

	int32 retries = 0;
	pid_t child = watch->process;
	bool hasChild = child >= 0;
	bigtime_t launchedAt = system_time();

	while (true) {
		bigtime_t ranFor = 0;
		if (hasChild) {
			status_t exitStatus;
			wait_for_thread(child, &exitStatus);
			ranFor = system_time() - launchedAt;
			hasChild = false;
		}

		BAutolock locker(fLock);
		if (fQuitting)
			return B_OK;

		struct service* service = _FindWatchedService(*watch);
		if (service == NULL)
			return B_OK;

		// Do not let a later stop signal a process that is already gone.
		service->process = -1;

		if (ranFor >= kStableTime)
			retries = 0;

		if (retries >= kMaxRetries) {
			printf("Service '%s' keeps exiting, giving up on it\n",
				watch->name.c_str());
			return B_OK;
		}

		bigtime_t delay = 1000000LL << (retries < 6 ? retries : 6);
		if (delay > kMaxDelay)
			delay = kMaxDelay;
		retries++;

		printf("Service '%s' exited, restarting it in %" B_PRIdBIGTIME
			" ms\n", watch->name.c_str(), delay / 1000);

		locker.Unlock();

		if (!_Sleep(delay))
			return B_OK;

		locker.Lock();
		if (fQuitting)
			return B_OK;

		service = _FindWatchedService(*watch);
		if (service == NULL)
			return B_OK;

		_LaunchService(*service, -1);
		if (service->process >= 0) {
			child = service->process;
			hasChild = true;
			launchedAt = system_time();
		}
	}
}


bool
Services::_Sleep(bigtime_t microseconds)
{
	static const bigtime_t kSlice = 100000LL;
	while (microseconds > 0) {
		bigtime_t slice = microseconds < kSlice ? microseconds : kSlice;
		snooze(slice);
		microseconds -= slice;

		BAutolock locker(fLock);
		if (fQuitting)
			return false;
	}
	return true;
}


status_t
Services::_Listener()
{
	while (true) {
		fLock.Lock();
		fd_set set = fSet;
		fLock.Unlock();

		if (select(fMaxSocket, &set, NULL, NULL, NULL) < 0) {
			if (errno == EINTR)
				continue;
			// sleep a bit before trying again
			snooze(1000000LL);
		}

		if (FD_ISSET(fReadPipe, &set)) {
			char command;
			if (read(fReadPipe, &command, 1) == 1 && command == 'q')
				break;
		}

		BAutolock locker(fLock);

		for (int i = fMinSocket; i < fMaxSocket; i++) {
			if (!FD_ISSET(i, &set))
				continue;

			ServiceSocketMap::iterator iterator = fSocketMap.find(i);
			if (iterator == fSocketMap.end())
				continue;

			struct service_connection& connection = *iterator->second;
			int socket;

			if (connection.Type() == SOCK_STREAM) {
				// accept incoming connection
				int value = 1;
				ioctl(i, FIONBIO, &value, sizeof(value));
					// make sure we don't wait for the connection

				socket = accept(connection.socket, NULL, NULL);

				value = 0;
				ioctl(i, FIONBIO, &value, sizeof(value));

				if (socket < 0)
					continue;
			} else
				socket = connection.socket;

			// launch this service's handler

			_LaunchService(*connection.owner, socket);
		}
	}
	return B_OK;
}


/*static*/ status_t
Services::_Listener(void* _self)
{
	Services* self = (Services*)_self;
	return self->_Listener();
}
