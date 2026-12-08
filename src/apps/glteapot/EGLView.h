/*
 * Copyright 2026, The RenkuOS authors.
 * Distributed under the terms of the MIT License.
 *
 * SPDX-License-Identifier: MIT
 *
 * A BView that owns an EGL window surface through Mesa's Haiku BitmapHook,
 * the window model the p5 EGL tests use. This replaces BGLView: the Haiku
 * GL kit's renderer is not present in this image, so GLTeapot talks to the
 * Mesa EGL vendor directly.
 */
#ifndef EGL_VIEW_H
#define EGL_VIEW_H


#include <Bitmap.h>
#include <DirectWindow.h>
#include <View.h>

#include <EGL/egl.h>

#include "hgl_sw_winsys.h"


class EGLView : public BView, public BitmapHook {
public:
								EGLView(BRect frame, const char* name,
									uint32 resizingMode = B_FOLLOW_ALL,
									uint32 flags = B_WILL_DRAW);
	virtual						~EGLView();

	// BitmapHook
	virtual	void				GetSize(uint32_t& width, uint32_t& height);
	virtual	BBitmap*			SetBitmap(BBitmap* bitmap);

	// BView
	virtual	void				AttachedToWindow();
	virtual	void				DetachedFromWindow();
	virtual	void				FrameResized(float width, float height);
	virtual	void				Draw(BRect updateRect);

	// GL context handling; the draw thread brackets each frame with these.
	status_t					LockGL();
	void						UnlockGL();

	// The EGL window path is never direct; keep the BGLView API the app uses.
	void						EnableDirectMode(bool enable) {}
	void						DirectConnected(direct_buffer_info* info) {}

private:
	status_t					_EnsureContext();

	BBitmap*					fBitmap;
	EGLDisplay					fDisplay;
	EGLSurface					fSurface;
	EGLContext					fContext;
	EGLConfig					fConfig;
	int32						fWidth;
	int32						fHeight;
	sem_id						fLock;
	bool						fInitialized;
};


#endif	// EGL_VIEW_H
