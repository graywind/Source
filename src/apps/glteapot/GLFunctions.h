/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * GL entry points resolved through EGL for the EGL window path. The Haiku
 * GL kit's BGLView has no renderer in this image, so the app talks to the
 * Mesa EGL vendor directly and every GL call goes through these pointers.
 */
#ifndef GL_FUNCTIONS_H
#define GL_FUNCTIONS_H


#include <SupportDefs.h>

#include <GL/gl.h>

#include <EGL/egl.h>


extern void (*p_glBegin)(GLenum mode);
extern void (*p_glBlendFunc)(GLenum sfactor, GLenum dfactor);
extern void (*p_glClear)(GLbitfield mask);
extern void (*p_glClearColor)(GLclampf red, GLclampf green, GLclampf blue,
	GLclampf alpha);
extern void (*p_glColor3f)(GLfloat red, GLfloat green, GLfloat blue);
extern void (*p_glColor3fv)(const GLfloat* v);
extern void (*p_glCullFace)(GLenum mode);
extern void (*p_glDepthFunc)(GLenum func);
extern void (*p_glDepthMask)(GLboolean flag);
extern void (*p_glDisable)(GLenum cap);
extern void (*p_glEnable)(GLenum cap);
extern void (*p_glEnd)(void);
extern void (*p_glFogf)(GLenum pname, GLfloat param);
extern void (*p_glFogfv)(GLenum pname, const GLfloat* params);
extern void (*p_glFrontFace)(GLenum mode);
extern void (*p_glLightfv)(GLenum light, GLenum pname,
	const GLfloat* params);
extern void (*p_glLightModelfv)(GLenum pname, const GLfloat* params);
extern void (*p_glLoadIdentity)(void);
extern void (*p_glMaterialf)(GLenum face, GLenum pname, GLfloat param);
extern void (*p_glMaterialfv)(GLenum face, GLenum pname,
	const GLfloat* params);
extern void (*p_glMatrixMode)(GLenum mode);
extern void (*p_glMultMatrixd)(const GLdouble* m);
extern void (*p_glMultMatrixf)(const GLfloat* m);
extern void (*p_glNormal3f)(GLfloat nx, GLfloat ny, GLfloat nz);
extern void (*p_glOrtho)(GLdouble left, GLdouble right, GLdouble bottom,
	GLdouble top, GLdouble nearval, GLdouble farval);
extern void (*p_glPolygonMode)(GLenum face, GLenum mode);
extern void (*p_glPopAttrib)(void);
extern void (*p_glPopMatrix)(void);
extern void (*p_glPushAttrib)(GLbitfield mask);
extern void (*p_glPushMatrix)(void);
extern void (*p_glReadBuffer)(GLenum mode);
extern void (*p_glReadPixels)(GLint x, GLint y, GLsizei width, GLsizei height,
	GLenum format, GLenum type, void* pixels);
extern void (*p_glScalef)(GLfloat x, GLfloat y, GLfloat z);
extern void (*p_glShadeModel)(GLenum mode);
extern void (*p_glTranslatef)(GLfloat x, GLfloat y, GLfloat z);
extern void (*p_glVertex2f)(GLfloat x, GLfloat y);
extern void (*p_glVertex3f)(GLfloat x, GLfloat y, GLfloat z);
extern void (*p_glViewport)(GLint x, GLint y, GLsizei width, GLsizei height);
extern const GLubyte* (*p_glGetString)(GLenum name);

status_t init_gl_functions(void);


#define glBegin			p_glBegin
#define glBlendFunc		p_glBlendFunc
#define glClear			p_glClear
#define glClearColor	p_glClearColor
#define glColor3f		p_glColor3f
#define glColor3fv		p_glColor3fv
#define glCullFace		p_glCullFace
#define glDepthFunc		p_glDepthFunc
#define glDepthMask		p_glDepthMask
#define glDisable		p_glDisable
#define glEnable		p_glEnable
#define glEnd			p_glEnd
#define glFogf			p_glFogf
#define glFogfv			p_glFogfv
#define glFrontFace		p_glFrontFace
#define glLightfv		p_glLightfv
#define glLightModelfv	p_glLightModelfv
#define glLoadIdentity	p_glLoadIdentity
#define glMaterialf		p_glMaterialf
#define glMaterialfv	p_glMaterialfv
#define glMatrixMode	p_glMatrixMode
#define glMultMatrixd	p_glMultMatrixd
#define glMultMatrixf	p_glMultMatrixf
#define glNormal3f		p_glNormal3f
#define glOrtho			p_glOrtho
#define glPolygonMode	p_glPolygonMode
#define glPopAttrib		p_glPopAttrib
#define glPopMatrix		p_glPopMatrix
#define glPushAttrib	p_glPushAttrib
#define glPushMatrix	p_glPushMatrix
#define glReadBuffer	p_glReadBuffer
#define glReadPixels	p_glReadPixels
#define glScalef		p_glScalef
#define glShadeModel	p_glShadeModel
#define glTranslatef	p_glTranslatef
#define glVertex2f		p_glVertex2f
#define glVertex3f		p_glVertex3f
#define glViewport		p_glViewport
#define glGetString		p_glGetString


#endif	/* GL_FUNCTIONS_H */
