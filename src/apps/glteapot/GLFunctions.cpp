/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 */

#include "GLFunctions.h"

#include <stdio.h>


void (*p_glBegin)(GLenum mode);
void (*p_glBlendFunc)(GLenum sfactor, GLenum dfactor);
void (*p_glClear)(GLbitfield mask);
void (*p_glClearColor)(GLclampf red, GLclampf green, GLclampf blue,
	GLclampf alpha);
void (*p_glColor3f)(GLfloat red, GLfloat green, GLfloat blue);
void (*p_glColor3fv)(const GLfloat* v);
void (*p_glCullFace)(GLenum mode);
void (*p_glDepthFunc)(GLenum func);
void (*p_glDepthMask)(GLboolean flag);
void (*p_glDisable)(GLenum cap);
void (*p_glEnable)(GLenum cap);
void (*p_glEnd)(void);
void (*p_glFogf)(GLenum pname, GLfloat param);
void (*p_glFogfv)(GLenum pname, const GLfloat* params);
void (*p_glFrontFace)(GLenum mode);
void (*p_glLightfv)(GLenum light, GLenum pname, const GLfloat* params);
void (*p_glLightModelfv)(GLenum pname, const GLfloat* params);
void (*p_glLoadIdentity)(void);
void (*p_glMaterialf)(GLenum face, GLenum pname, GLfloat param);
void (*p_glMaterialfv)(GLenum face, GLenum pname, const GLfloat* params);
void (*p_glMatrixMode)(GLenum mode);
void (*p_glMultMatrixd)(const GLdouble* m);
void (*p_glMultMatrixf)(const GLfloat* m);
void (*p_glNormal3f)(GLfloat nx, GLfloat ny, GLfloat nz);
void (*p_glOrtho)(GLdouble left, GLdouble right, GLdouble bottom,
	GLdouble top, GLdouble nearval, GLdouble farval);
void (*p_glPolygonMode)(GLenum face, GLenum mode);
void (*p_glPopAttrib)(void);
void (*p_glPopMatrix)(void);
void (*p_glPushAttrib)(GLbitfield mask);
void (*p_glPushMatrix)(void);
void (*p_glReadBuffer)(GLenum mode);
void (*p_glReadPixels)(GLint x, GLint y, GLsizei width, GLsizei height,
	GLenum format, GLenum type, void* pixels);
void (*p_glScalef)(GLfloat x, GLfloat y, GLfloat z);
void (*p_glShadeModel)(GLenum mode);
void (*p_glTranslatef)(GLfloat x, GLfloat y, GLfloat z);
void (*p_glVertex2f)(GLfloat x, GLfloat y);
void (*p_glVertex3f)(GLfloat x, GLfloat y, GLfloat z);
void (*p_glViewport)(GLint x, GLint y, GLsizei width, GLsizei height);
const GLubyte* (*p_glGetString)(GLenum name);


status_t
init_gl_functions()
{
	// Assign through typed locals so the compiler checks the signatures.
	int missing = 0;
	p_glBegin = (void (*)(GLenum))eglGetProcAddress("glBegin");
	p_glBlendFunc = (void (*)(GLenum, GLenum))eglGetProcAddress("glBlendFunc");
	p_glClear = (void (*)(GLbitfield))eglGetProcAddress("glClear");
	p_glClearColor = (void (*)(GLclampf, GLclampf, GLclampf, GLclampf))
		eglGetProcAddress("glClearColor");
	p_glColor3f = (void (*)(GLfloat, GLfloat, GLfloat))
		eglGetProcAddress("glColor3f");
	p_glColor3fv = (void (*)(const GLfloat*))
		eglGetProcAddress("glColor3fv");
	p_glCullFace = (void (*)(GLenum))eglGetProcAddress("glCullFace");
	p_glDepthFunc = (void (*)(GLenum))eglGetProcAddress("glDepthFunc");
	p_glDepthMask = (void (*)(GLboolean))eglGetProcAddress("glDepthMask");
	p_glDisable = (void (*)(GLenum))eglGetProcAddress("glDisable");
	p_glEnable = (void (*)(GLenum))eglGetProcAddress("glEnable");
	p_glEnd = (void (*)(void))eglGetProcAddress("glEnd");
	p_glFogf = (void (*)(GLenum, GLfloat))eglGetProcAddress("glFogf");
	p_glFogfv = (void (*)(GLenum, const GLfloat*))
		eglGetProcAddress("glFogfv");
	p_glFrontFace = (void (*)(GLenum))eglGetProcAddress("glFrontFace");
	p_glLightfv = (void (*)(GLenum, GLenum, const GLfloat*))
		eglGetProcAddress("glLightfv");
	p_glLightModelfv = (void (*)(GLenum, const GLfloat*))
		eglGetProcAddress("glLightModelfv");
	p_glLoadIdentity = (void (*)(void))eglGetProcAddress("glLoadIdentity");
	p_glMaterialf = (void (*)(GLenum, GLenum, GLfloat))
		eglGetProcAddress("glMaterialf");
	p_glMaterialfv = (void (*)(GLenum, GLenum, const GLfloat*))
		eglGetProcAddress("glMaterialfv");
	p_glMatrixMode = (void (*)(GLenum))eglGetProcAddress("glMatrixMode");
	p_glMultMatrixd = (void (*)(const GLdouble*))
		eglGetProcAddress("glMultMatrixd");
	p_glMultMatrixf = (void (*)(const GLfloat*))
		eglGetProcAddress("glMultMatrixf");
	p_glNormal3f = (void (*)(GLfloat, GLfloat, GLfloat))
		eglGetProcAddress("glNormal3f");
	p_glOrtho = (void (*)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble,
		GLdouble))eglGetProcAddress("glOrtho");
	p_glPolygonMode = (void (*)(GLenum, GLenum))
		eglGetProcAddress("glPolygonMode");
	p_glPopAttrib = (void (*)(void))eglGetProcAddress("glPopAttrib");
	p_glPopMatrix = (void (*)(void))eglGetProcAddress("glPopMatrix");
	p_glPushAttrib = (void (*)(GLbitfield))eglGetProcAddress("glPushAttrib");
	p_glPushMatrix = (void (*)(void))eglGetProcAddress("glPushMatrix");
	p_glReadBuffer = (void (*)(GLenum))eglGetProcAddress("glReadBuffer");
	p_glReadPixels = (void (*)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum,
		void*))eglGetProcAddress("glReadPixels");
	p_glScalef = (void (*)(GLfloat, GLfloat, GLfloat))
		eglGetProcAddress("glScalef");
	p_glShadeModel = (void (*)(GLenum))eglGetProcAddress("glShadeModel");
	p_glTranslatef = (void (*)(GLfloat, GLfloat, GLfloat))
		eglGetProcAddress("glTranslatef");
	p_glVertex2f = (void (*)(GLfloat, GLfloat))
		eglGetProcAddress("glVertex2f");
	p_glVertex3f = (void (*)(GLfloat, GLfloat, GLfloat))
		eglGetProcAddress("glVertex3f");
	p_glViewport = (void (*)(GLint, GLint, GLsizei, GLsizei))
		eglGetProcAddress("glViewport");
	p_glGetString = (const GLubyte* (*)(GLenum))
		eglGetProcAddress("glGetString");

	struct { const char* name; const void* pointer; } entries[] = {
		{ "glBegin", (const void*)p_glBegin },
		{ "glBlendFunc", (const void*)p_glBlendFunc },
		{ "glClear", (const void*)p_glClear },
		{ "glClearColor", (const void*)p_glClearColor },
		{ "glColor3f", (const void*)p_glColor3f },
		{ "glColor3fv", (const void*)p_glColor3fv },
		{ "glCullFace", (const void*)p_glCullFace },
		{ "glDepthFunc", (const void*)p_glDepthFunc },
		{ "glDepthMask", (const void*)p_glDepthMask },
		{ "glDisable", (const void*)p_glDisable },
		{ "glEnable", (const void*)p_glEnable },
		{ "glEnd", (const void*)p_glEnd },
		{ "glFogf", (const void*)p_glFogf },
		{ "glFogfv", (const void*)p_glFogfv },
		{ "glFrontFace", (const void*)p_glFrontFace },
		{ "glLightfv", (const void*)p_glLightfv },
		{ "glLightModelfv", (const void*)p_glLightModelfv },
		{ "glLoadIdentity", (const void*)p_glLoadIdentity },
		{ "glMaterialf", (const void*)p_glMaterialf },
		{ "glMaterialfv", (const void*)p_glMaterialfv },
		{ "glMatrixMode", (const void*)p_glMatrixMode },
		{ "glMultMatrixd", (const void*)p_glMultMatrixd },
		{ "glMultMatrixf", (const void*)p_glMultMatrixf },
		{ "glNormal3f", (const void*)p_glNormal3f },
		{ "glOrtho", (const void*)p_glOrtho },
		{ "glPolygonMode", (const void*)p_glPolygonMode },
		{ "glPopAttrib", (const void*)p_glPopAttrib },
		{ "glPopMatrix", (const void*)p_glPopMatrix },
		{ "glPushAttrib", (const void*)p_glPushAttrib },
		{ "glPushMatrix", (const void*)p_glPushMatrix },
		{ "glReadBuffer", (const void*)p_glReadBuffer },
		{ "glReadPixels", (const void*)p_glReadPixels },
		{ "glScalef", (const void*)p_glScalef },
		{ "glShadeModel", (const void*)p_glShadeModel },
		{ "glTranslatef", (const void*)p_glTranslatef },
		{ "glVertex2f", (const void*)p_glVertex2f },
		{ "glVertex3f", (const void*)p_glVertex3f },
		{ "glViewport", (const void*)p_glViewport },
		{ "glGetString", (const void*)p_glGetString },
	};
	for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); i++) {
		if (entries[i].pointer == NULL) {
			printf("glteapot: missing GL entry point %s\n", entries[i].name);
			missing++;
		}
	}

	return missing == 0 ? B_OK : B_ERROR;
}
