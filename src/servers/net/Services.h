/*
 * Copyright 2006-2015, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */
#ifndef SERVICES_H
#define SERVICES_H


#include <Handler.h>
#include <Locker.h>

#include <map>
#include <string>
#include <vector>
#include <sys/select.h>


struct service;
struct service_connection;
struct service_watch;
typedef std::map<std::string, service*> ServiceNameMap;
typedef std::map<int, service_connection*> ServiceSocketMap;


class Services : public BHandler {
public:
								Services(const BMessage& services);
	virtual						~Services();

			status_t			InitCheck() const;

	virtual void				MessageReceived(BMessage* message);

private:
			void				_NotifyListener(bool quit = false);
			void				_UpdateMinMaxSocket(int socket);
			status_t			_StartService(struct service& service);
			status_t			_StopService(struct service* service);
			status_t			_ToService(const BMessage& message,
									struct service*& service);
			void				_Update(const BMessage& services);
			status_t			_LaunchService(struct service& service,
									int socket);
			void				_StartWatcher(struct service& service);
			struct service*		_FindWatchedService(
									const struct service_watch& watch);
			status_t			_WatchService(struct service_watch* watch);
			bool				_Sleep(bigtime_t microseconds);
			status_t			_Listener();
	static	status_t			_Listener(void* self);
	static	status_t			_WatchService(void* watch);

private:
			thread_id			fListener;
			std::vector<thread_id> fWatchers;
			uint32				fNextWatchToken;
			bool				fQuitting;
			BLocker				fLock;
			ServiceNameMap		fNameMap;
			ServiceSocketMap	fSocketMap;
			uint32				fUpdate;
			int					fReadPipe;
			int					fWritePipe;
			int					fMinSocket;
			int					fMaxSocket;
			fd_set				fSet;
};


const static uint32 kMsgUpdateServices = 'srvU';


#endif	// SERVICES_H
