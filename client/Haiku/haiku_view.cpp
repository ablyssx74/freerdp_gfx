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

#include "haiku_window.h"
#include "haiku_view.h"
#include "haiku_gpu.h"

#include <math.h>


RDPView::RDPView(BRect rect) :
	BView(rect, "RDPView", B_FOLLOW_ALL, B_WILL_DRAW | B_PULSE_NEEDED | B_FRAME_EVENTS),
	showBar(false)
{
	RDPView(rect, rect.IntegerWidth(), rect.IntegerHeight());
}

RDPView::RDPView(BRect rect, int width, int height) :
	BView(rect, "RDPView", B_FOLLOW_ALL, B_WILL_DRAW | B_PULSE_NEEDED | B_FRAME_EVENTS),
	showBar(false),
	barView(NULL)
{
	buffer_width = width;
	buffer_height = height;
	lastButtons = 0;
	instance = NULL;

	BRect	fbRect = BRect(0, 0, buffer_width - 1, buffer_height - 1);
	bufferView = new BView(fbRect, "bufferView", B_FOLLOW_ALL_SIDES, 0);
	bufferBitmap = new BBitmap(fbRect, B_RGB32, true);
	bufferBitmap->AddChild(bufferView);

	font = be_bold_font;
	font.SetSize(14);
	SetFont(&font, B_FONT_ALL);

	title = BString("FreeRDP");
}

void
RDPView::AttachedToWindow(void)
{
	tickCount = 0;
}

void
RDPView::Pulse(void)
{
	uint32 dx = Bounds().Width() / 3;
	uint32 h = showBar ? 20:2;

	if (lastPos.y >= 0 && lastPos.y < h && lastPos.x > dx && lastPos.x < dx * 2 )
	{
		tickCount++;
		if (tickCount > 5)
		{
			showBar = true;
			Invalidate();
			UpdateBar();
		}
		return;
	}

	if (showBar)
	{
		showBar = false;
		Invalidate();
		UpdateBar();
	}
	tickCount = 0;
}

void
RDPView::SetInstance(freerdp *inst)
{
	instance = inst;
	title.SetTo(Window()->Title());
}

bool
RDPView::Scaled() const
{
	return instance != NULL && freerdp_settings_get_bool(instance->context->settings, FreeRDP_SmartSizing);
}

BRect
RDPView::PictureRect() const
{
	if (!Scaled())
		return BRect(0, 0, buffer_width - 1, buffer_height - 1);

	float width = Bounds().Width() + 1, height = Bounds().Height() + 1;
	float scale = min_c(width / buffer_width, height / buffer_height);
	float w = floorf(buffer_width * scale), h = floorf(buffer_height * scale);
	float left = floorf((width - w) / 2), top = floorf((height - h) / 2);
	return BRect(left, top, left + w - 1, top + h - 1);
}

BPoint
RDPView::ToRemote(BPoint where) const
{
	BRect picture = PictureRect();
	float x = (where.x - picture.left) * buffer_width / (picture.Width() + 1);
	float y = (where.y - picture.top) * buffer_height / (picture.Height() + 1);
	return BPoint(max_c(0, min_c(x, buffer_width - 1)), max_c(0, min_c(y, buffer_height - 1)));
}

void RDPView::MouseMoved(BPoint p, uint32 transit,const BMessage *message)
{
	rdpInput* input = instance->context->input;
	switch (transit)
	{
		case B_INSIDE_VIEW:
		case B_ENTERED_VIEW:
			{
				BPoint at = ToRemote(p);
				freerdp_input_send_mouse_event(input, PTR_FLAGS_MOVE, at.x, at.y);
				tickCount = 0;
				break;
			}
		case B_EXITED_VIEW:
			break;
		case B_OUTSIDE_VIEW:
			break;
	}
	lastPos = p;
}

void RDPView::MouseDown(BPoint p)
{
	rdpInput* input = instance->context->input;

	uint32 dx = Bounds().Width() / 3;
	uint32 h = showBar ? 20 : 2;

	uint32 buttons = Window()->CurrentMessage()->FindInt32("buttons");
	int32 clicks = Window()->CurrentMessage()->FindInt32("clicks");

	int flags = PTR_FLAGS_DOWN;

	if (buttons & B_PRIMARY_MOUSE_BUTTON)
			flags |= PTR_FLAGS_BUTTON1;
	if (buttons & B_SECONDARY_MOUSE_BUTTON)
			flags |= PTR_FLAGS_BUTTON2;
	if (buttons & B_TERTIARY_MOUSE_BUTTON)
			flags |= PTR_FLAGS_BUTTON2;

	if (showBar && buttons & B_PRIMARY_MOUSE_BUTTON) {
		BRect closeButtonRect(dx + 3, 3, dx + h - 3, h - 3);
		if (closeButtonRect.Contains(p))
		{
			freerdp_abort_connect_context(instance->context);
		}
		else if (clicks == 2)
		{
			Window()->Minimize(true);
			flags = 0;
		}
	}

	if (flags != 0)
		freerdp_input_send_mouse_event(input, flags, ToRemote(p).x, ToRemote(p).y);

	lastPos = p;
	lastButtons = buttons;
}

void RDPView::MouseUp(BPoint p)
{
	rdpInput* input = instance->context->input;

	uint32 buttons = Window()->CurrentMessage()->FindInt32("buttons");
	int flags = 0;

	if ((buttons ^ lastButtons) & B_PRIMARY_MOUSE_BUTTON)
			flags |= PTR_FLAGS_BUTTON1;
	if ((buttons ^ lastButtons) & B_SECONDARY_MOUSE_BUTTON)
			flags |= PTR_FLAGS_BUTTON2;
	if ((buttons ^lastButtons) & B_TERTIARY_MOUSE_BUTTON)
			flags |= PTR_FLAGS_BUTTON2;

	if (flags != 0)
		freerdp_input_send_mouse_event(input, flags, ToRemote(p).x, ToRemote(p).y);

	lastPos = p;
	lastButtons = buttons;
}

void
RDPView::Draw(BRect r)
{
	if (haiku_gpu_active())
		return;		// the card's view covers this one

	uint32 dx = Bounds().Width() / 3;
	uint32 h = showBar ? 20 : 2;

	if (Scaled()) {
		BRect picture = PictureRect(), bounds = Bounds();
		SetDrawingMode(B_OP_COPY);
		SetHighColor(0, 0, 0);
		// the bars beside a picture of another shape than the window
		if (picture.left > bounds.left) {
			FillRect(BRect(bounds.left, bounds.top, picture.left - 1, bounds.bottom));
			FillRect(BRect(picture.right + 1, bounds.top, bounds.right, bounds.bottom));
		}
		if (picture.top > bounds.top) {
			FillRect(BRect(bounds.left, bounds.top, bounds.right, picture.top - 1));
			FillRect(BRect(bounds.left, picture.bottom + 1, bounds.right, bounds.bottom));
		}
		DrawBitmap(bufferBitmap, bufferBitmap->Bounds(), picture, B_FILTER_BITMAP_BILINEAR);
	} else
		DrawBitmap(bufferBitmap, r, r);

	if (showBar)
	{
		BRect r(dx, -1, dx * 2, h);
		SetDrawingMode(B_OP_COPY);

		SetHighColor(255, 203, 0);
		SetLowColor(255, 203, 0);
		FillRect(r);
		SetHighColor(179, 143, 0);
		SetLowColor(179, 143, 0);
		StrokeRect(r);

		SetDrawingMode(B_OP_ALPHA);
		BRect closeButtonRect(dx + 3, 3, dx + h - 3, h - 3);
		StrokeRect(closeButtonRect);

		SetHighColor(0, 0, 0);
		SetLowColor(0, 0, 0);
		float width = font.StringWidth(title);
		DrawString(title, BPoint(Bounds().Width()/2 - width/2, 16));
	}
}

// The yellow bar of the top middle, over the card's view (which is a view of its own, that this cannot draw on).
class RDPBarView : public BView
{
public:
	RDPBarView(BRect frame, RDPView* owner, const BString& title) :
		BView(frame, "bar", B_FOLLOW_NONE, B_WILL_DRAW), fOwner(owner), fTitle(title)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
		fFont = be_bold_font;
		fFont.SetSize(14);
	}

	virtual void Draw(BRect)
	{
		BRect bounds = Bounds();
		float h = bounds.Height();
		SetDrawingMode(B_OP_COPY);
		SetHighColor(255, 203, 0);
		SetLowColor(255, 203, 0);
		FillRect(bounds);
		SetHighColor(179, 143, 0);
		SetLowColor(179, 143, 0);
		StrokeRect(bounds);

		SetDrawingMode(B_OP_ALPHA);
		StrokeRect(BRect(3, 3, h - 3, h - 3));

		SetHighColor(0, 0, 0);
		SetLowColor(0, 0, 0);
		SetFont(&fFont, B_FONT_ALL);
		float width = fFont.StringWidth(fTitle);
		DrawString(fTitle, BPoint(bounds.Width() / 2 - width / 2, 16));
	}

	virtual void MouseDown(BPoint where) { fOwner->MouseDown(ConvertToParent(where)); }
	virtual void MouseUp(BPoint where) { fOwner->MouseUp(ConvertToParent(where)); }
	virtual void MouseMoved(BPoint where, uint32 transit, const BMessage* message)
	{
		fOwner->MouseMoved(ConvertToParent(where), transit, message);
	}

private:
	RDPView* fOwner;
	BString fTitle;
	BFont fFont;
};


void
RDPView::UpdateBar()
{
	if (!haiku_gpu_active())
		return;
	if (showBar) {
		if (barView == NULL) {
			uint32 dx = Bounds().Width() / 3;
			barView = new RDPBarView(BRect(dx, 0, dx * 2, 20), this, title);
			AddChild(barView);
		} else if (barView->IsHidden())
			barView->Show();
	} else if (barView != NULL && !barView->IsHidden())
		barView->Hide();
}


void
RDPView::Paint()
{
  if (LockLooper())
  {
 	 bufferView->LockLooper();
 	 SetDrawingMode(B_OP_COPY);
	 if (Scaled())
		 DrawBitmap(bufferBitmap, bufferBitmap->Bounds(), PictureRect(), B_FILTER_BITMAP_BILINEAR);
	 else
		 DrawBitmap(bufferBitmap);
	 bufferView->UnlockLooper();
	 UnlockLooper();
	}
}

void
RDPView::SetBufferSize(int width, int height)
{
	delete bufferBitmap;    // (the view in it goes with it)
	buffer_width = width;
	buffer_height = height;
	BRect fbRect = BRect(0, 0, width - 1, height - 1);
	bufferView = new BView(fbRect, "bufferView", B_FOLLOW_ALL_SIDES, 0);
	bufferBitmap = new BBitmap(fbRect, B_RGB32, true);
	bufferBitmap->AddChild(bufferView);
}

// Copies a rectangle of FreeRDP's picture, four bytes a pixel like the bitmap.
void
RDPView::CopyIn(const uint8* source, uint32 stride, int x, int y, int w, int h)
{
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (w > buffer_width - x)
		w = buffer_width - x;
	if (h > buffer_height - y)
		h = buffer_height - y;
	if (w <= 0 || h <= 0)
		return;

	uint8* bits = (uint8*)bufferBitmap->Bits();
	int32 row = bufferBitmap->BytesPerRow();
	for (int i = y; i < y + h; i++)
		memcpy(bits + i * row + x * 4, source + i * stride + x * 4, w * 4);
}

uint32 *
RDPView::GetBuffer()
{
	if (bufferBitmap)
		return (uint32*)bufferBitmap->Bits();

	return NULL;
}

uint32
RDPView::GetBufferSize()
{
	if (bufferBitmap)
		return bufferBitmap->BitsLength()/4;

	return 0;
}
