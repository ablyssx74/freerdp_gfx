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


RDPView::RDPView(BRect rect) :
	BView(rect, "RDPView", B_FOLLOW_ALL, B_WILL_DRAW | B_PULSE_NEEDED | B_FRAME_EVENTS),
	showBar(false)
{
	RDPView(rect, rect.IntegerWidth(), rect.IntegerHeight());
}

RDPView::RDPView(BRect rect, int width, int height) :
	BView(rect, "RDPView", B_FOLLOW_ALL, B_WILL_DRAW | B_PULSE_NEEDED | B_FRAME_EVENTS),
	showBar(false)
{
	buffer_width = width;
	buffer_height = height;
	lastButtons = 0;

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
		}
		return;
	}

	if (showBar)
	{
		showBar = false;
		Invalidate();
	}
	tickCount = 0;
}

void
RDPView::SetInstance(freerdp *inst)
{
	instance = inst;
	title.SetTo(Window()->Title());
}

void RDPView::MouseMoved(BPoint p, uint32 transit,const BMessage *message)
{
	rdpInput* input = instance->input;
	switch (transit)
	{
		case B_INSIDE_VIEW:
		case B_ENTERED_VIEW:
			{
				input->MouseEvent(input, PTR_FLAGS_MOVE, p.x, p.y);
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
	rdpInput* input = instance->input;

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
			freerdp_abort_connect(instance);
		}
		else if (clicks == 2)
		{
			Window()->Minimize(true);
			flags = 0;
		}
	}

	if (flags != 0)
		input->MouseEvent(input, flags, p.x, p.y);

	lastPos = p;
	lastButtons = buttons;
}

void RDPView::MouseUp(BPoint p)
{
	rdpInput* input = instance->input;

	uint32 buttons = Window()->CurrentMessage()->FindInt32("buttons");
	int flags = 0;

	if ((buttons ^ lastButtons) & B_PRIMARY_MOUSE_BUTTON)
			flags |= PTR_FLAGS_BUTTON1;
	if ((buttons ^ lastButtons) & B_SECONDARY_MOUSE_BUTTON)
			flags |= PTR_FLAGS_BUTTON2;
	if ((buttons ^lastButtons) & B_TERTIARY_MOUSE_BUTTON)
			flags |= PTR_FLAGS_BUTTON2;

	if (flags != 0)
		input->MouseEvent(input, flags, p.x, p.y);

	lastPos = p;
	lastButtons = buttons;
}

void
RDPView::Draw(BRect r)
{
	uint32 dx = Bounds().Width() / 3;
	uint32 h = showBar ? 20 : 2;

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

void
RDPView::Paint()
{
  if (LockLooper())
  {
 	 bufferView->LockLooper();
 	 SetDrawingMode(B_OP_COPY);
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
