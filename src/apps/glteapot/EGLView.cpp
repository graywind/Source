/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 */

#include "EGLView.h"

#include <stdio.h>
#include <Window.h>

#include "GLFunctions.h"


EGLView::EGLView(BRect frame, const char* name, uint32 resizingMode,
	uint32 flags)
	:
	BView(frame, name, resizingMode, flags),
	fBitmap(NULL),
	fDisplay(EGL_NO_DISPLAY),
	fSurface(EGL_NO_SURFACE),
	fContext(EGL_NO_CONTEXT),
	fConfig(NULL),
	fWidth(0),
	fHeight(0),
	fLock(-1),
	fInitialized(false)
{
	fLock = create_sem(1, "EGL view lock");
}


EGLView::~EGLView()
{
	if (fSurface != EGL_NO_SURFACE) {
		eglMakeCurrent(fDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE,
			EGL_NO_CONTEXT);
		eglDestroySurface(fDisplay, fSurface);
	}
	if (fContext != EGL_NO_CONTEXT)
		eglDestroyContext(fDisplay, fContext);
	if (fDisplay != EGL_NO_DISPLAY)
		eglTerminate(fDisplay);
	if (fLock >= B_OK)
		delete_sem(fLock);
}


void
EGLView::GetSize(uint32_t& width, uint32_t& height)
{
	width = (uint32_t)Bounds().Width() + 1;
	height = (uint32_t)Bounds().Height() + 1;
}


BBitmap*
EGLView::SetBitmap(BBitmap* bitmap)
{
	BBitmap* old = fBitmap;
	fBitmap = bitmap;
	if (bitmap != NULL && Window() != NULL) {
		if (Window()->IsLocked())
			Invalidate();
		else if (Window()->Lock()) {
			Invalidate();
			Window()->Unlock();
		}
	}
	return old;
}


void
EGLView::Draw(BRect updateRect)
{
	if (fBitmap == NULL)
		return;
	SetDrawingMode(B_OP_COPY);
	DrawBitmap(fBitmap, BPoint(0, 0));
}


void
EGLView::AttachedToWindow()
{
	BView::AttachedToWindow();
}


void
EGLView::DetachedFromWindow()
{
	BView::DetachedFromWindow();
}


void
EGLView::FrameResized(float width, float height)
{
	BView::FrameResized(width, height);

	// Recreate the surface at the new size on the next frame.
	if (LockGL() == B_OK)
		UnlockGL();
	if (fSurface != EGL_NO_SURFACE) {
		eglMakeCurrent(fDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE,
			EGL_NO_CONTEXT);
		eglDestroySurface(fDisplay, fSurface);
		fSurface = EGL_NO_SURFACE;
	}
}


status_t
EGLView::_EnsureContext()
{
	if (fDisplay == EGL_NO_DISPLAY) {
		fDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
		if (fDisplay == EGL_NO_DISPLAY || !eglInitialize(fDisplay, NULL, NULL)
				|| !eglBindAPI(EGL_OPENGL_API)) {
			printf("glteapot: EGL init failed %#x\n", eglGetError());
			fDisplay = EGL_NO_DISPLAY;
			return B_ERROR;
		}

		EGLint attribs[] = {
			EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
			EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
			EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
			EGL_NONE
		};
		EGLint count = 0;
		if (!eglChooseConfig(fDisplay, attribs, &fConfig, 1, &count)
				|| count < 1) {
			printf("glteapot: eglChooseConfig failed %#x\n",
				eglGetError());
			return B_ERROR;
		}

		fContext = eglCreateContext(fDisplay, fConfig, EGL_NO_CONTEXT, NULL);
		if (fContext == EGL_NO_CONTEXT) {
			printf("glteapot: eglCreateContext failed %#x\n",
				eglGetError());
			return B_ERROR;
		}

		if (!fInitialized && init_gl_functions() == B_OK) {
			fInitialized = true;
			printf("glteapot: renderer %s\n",
				(const char*)p_glGetString(GL_RENDERER));
		}
	}

	const int32 width = (int32)Bounds().Width() + 1;
	const int32 height = (int32)Bounds().Height() + 1;
	if (fSurface == EGL_NO_SURFACE || width != fWidth || height != fHeight) {
		if (fSurface != EGL_NO_SURFACE) {
			eglMakeCurrent(fDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE,
				EGL_NO_CONTEXT);
			eglDestroySurface(fDisplay, fSurface);
		}

		printf("glteapot: creating window surface %dx%d\n", (int)width,
			(int)height);
		fSurface = eglCreateWindowSurface(fDisplay, fConfig,
			(EGLNativeWindowType)(uintptr_t)(BitmapHook*)this, NULL);
		printf("glteapot: window surface %p\n", (void*)fSurface);
		if (fSurface == EGL_NO_SURFACE) {
			printf("glteapot: eglCreateWindowSurface failed %#x\n",
				eglGetError());
			return B_ERROR;
		}

		fWidth = width;
		fHeight = height;
	}

	printf("glteapot: making current\n");
	if (!eglMakeCurrent(fDisplay, fSurface, fSurface, fContext)) {
		printf("glteapot: eglMakeCurrent failed %#x\n", eglGetError());
		return B_ERROR;
	}

	return B_OK;
}


status_t
EGLView::LockGL()
{
	if (fLock < B_OK)
		return B_ERROR;
	if (acquire_sem(fLock) != B_OK)
		return B_ERROR;

	// The Mesa Haiku EGL platform and its BitmapHook expect the window lock
	// (the p5 tests render from the window thread); hold it for the frame.
	if (Window() != NULL && !Window()->IsLocked() && !Window()->Lock()) {
		release_sem(fLock);
		return B_ERROR;
	}

	if (_EnsureContext() != B_OK) {
		if (Window() != NULL && Window()->IsLocked())
			Window()->Unlock();
		release_sem(fLock);
		return B_ERROR;
	}
	return B_OK;
}


void
EGLView::UnlockGL()
{
	EGLBoolean swapped = eglSwapBuffers(fDisplay, fSurface);
	static int swaps = 0;
	if ((swaps++ % 30) == 0)
		printf("glteapot: swap %d -> %d (err %#x)\n", swaps, swapped,
			eglGetError());
	if (Window() != NULL && Window()->IsLocked())
		Window()->Unlock();
	release_sem(fLock);
}
