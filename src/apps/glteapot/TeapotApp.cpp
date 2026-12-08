/*
	Copyright 1999, Be Incorporated.   All Rights Reserved.
	This file may be used under the terms of the Be Sample Code License.
*/


#include "TeapotApp.h"

#include <Catalog.h>
#include <stdio.h>


int
main(int argc, char** argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	printf("glteapot: main start\n");
	TeapotApp* app = new TeapotApp("application/x-vnd.Haiku-GLTeapot");
	printf("glteapot: app constructed, entering Run\n");
	app->Run();
	delete app;	
	return 0;
}


TeapotApp::TeapotApp(const char* sign)
	:
	BApplication(sign)
{
	printf("glteapot: creating window\n");
	fTeapotWindow = new TeapotWindow(BRect(5, 25, 300, 315),
		B_TRANSLATE_SYSTEM_NAME("GLTeapot"), B_TITLED_WINDOW, 0);
	printf("glteapot: window created, showing\n");
	fTeapotWindow->Show();
	printf("glteapot: window shown\n");
}


void
TeapotApp::MessageReceived(BMessage* msg)
{
	switch (msg->what) {

		default:
			BApplication::MessageReceived(msg);
	}		
}
