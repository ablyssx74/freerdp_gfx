/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2018-2022 Gerasim Troeglazov <3deyes@gmail.com>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef FREERDP_CLIENT_HAIKU_VIEW_H
#define FREERDP_CLIENT_HAIKU_VIEW_H

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <SupportDefs.h>
#include <Bitmap.h>
#include <String.h>
#include <Font.h>
#include <View.h>
#include <Rect.h>
#include <TranslationUtils.h>
#include <TranslatorFormats.h>

#include "haiku_freerdp.h"

class RDPGlView;
class RDPBarView;

class RDPView : public BView 
{
		friend class RDPGlView;
		friend class RDPBarView;
 public:
		RDPView(BRect rect);
		RDPView(BRect rect, int width, int height);
		~RDPView() { };

		void 	Paint();
		void	UpdateBar();	// the yellow bar at the top, when the card draws the picture
		void 	SetBufferSize(int width, int height);
		void 	SetInstance(freerdp *instance);
		void	CopyIn(const uint8* source, uint32 stride, int x, int y, int w, int h);
		uint32	*GetBuffer();
		uint32	GetBufferSize();
		BPoint	GetLastMousePos() { return lastPos; };
		// With /smart-sizing the picture is stretched to the view, keeping its shape.
		bool	Scaled() const;
		BRect	PictureRect() const;
		BPoint	ToRemote(BPoint where) const;	// a point of the view as one of the server's screen

		int		Width() { return buffer_width; };
		int		Height() { return buffer_height; };
protected:
		virtual void	Draw(BRect r);
		virtual void 	MouseDown(BPoint p);
 		virtual void 	MouseUp(BPoint p);
 		virtual void 	MouseMoved(BPoint point, uint32 transit, const BMessage *message);
 		virtual void 	Pulse(void);
 		virtual void 	AttachedToWindow(void);

private:
		freerdp *instance;

 		int		buffer_width;
 		int		buffer_height;
		BView	*bufferView;
		BBitmap *bufferBitmap;
		uint32  lastButtons;
		BPoint	lastPos;
		uint32	tickCount;
		bool	showBar;
		BFont 	font;
		BString title;
		RDPBarView *barView;
};

#endif // FREERDP_CLIENT_HAIKU_VIEW_H
