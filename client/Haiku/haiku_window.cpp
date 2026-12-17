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
#include "haiku_clipboard.h"

#include <Application.h>
#include <Window.h>
#include <Clipboard.h>

static const uint32 haiku_scan_codes[] = {
VK_ESCAPE, VK_F1, VK_F2, VK_F3, VK_F4, VK_F5,
VK_F6, VK_F7, VK_F8, VK_F9, VK_F10, VK_F11, VK_F12, VK_PRINT, VK_SCROLL, 0,
//////////
VK_OEM_3,VK_KEY_1,VK_KEY_2,VK_KEY_3,VK_KEY_4,VK_KEY_5,VK_KEY_6,VK_KEY_7,VK_KEY_8,
VK_KEY_9,VK_KEY_0,VK_OEM_MINUS,VK_OEM_PLUS,VK_BACK,VK_INSERT|KBDEXT,
VK_HOME|KBDEXT,VK_PRIOR|KBDEXT,VK_NUMLOCK,VK_DIVIDE|KBDEXT,VK_MULTIPLY,VK_SUBTRACT,
//////////
VK_TAB,VK_KEY_Q,VK_KEY_W,VK_KEY_E,VK_KEY_R,VK_KEY_T,VK_KEY_Y,VK_KEY_U,VK_KEY_I,
VK_KEY_O,VK_KEY_P,VK_OEM_4,VK_OEM_6,VK_OEM_5,VK_DELETE|KBDEXT,VK_END|KBDEXT,VK_NEXT|KBDEXT,
VK_NUMPAD7,VK_NUMPAD8,VK_NUMPAD9,VK_ADD,
//////////
VK_CAPITAL,VK_KEY_A,VK_KEY_S,VK_KEY_D,VK_KEY_F,VK_KEY_G,VK_KEY_H,VK_KEY_J,VK_KEY_K,VK_KEY_L,VK_OEM_1,VK_OEM_7,VK_RETURN,
VK_NUMPAD4,VK_NUMPAD5,VK_NUMPAD6,
//////////
VK_LSHIFT,VK_KEY_Z,VK_KEY_X,VK_KEY_C,VK_KEY_V,VK_KEY_B,VK_KEY_N,VK_KEY_M,VK_OEM_COMMA,VK_OEM_PERIOD,VK_OEM_2,
VK_RSHIFT,VK_UP|KBDEXT,VK_NUMPAD1,VK_NUMPAD2,VK_NUMPAD3,VK_RETURN|KBDEXT,
//////////
VK_LCONTROL,VK_LMENU,VK_SPACE,VK_RMENU,VK_RCONTROL,VK_LEFT|KBDEXT,VK_DOWN|KBDEXT,VK_RIGHT|KBDEXT,VK_NUMPAD0,VK_DECIMAL,
VK_LWIN|KBDEXT,VK_RWIN|KBDEXT,127,0
};


// Num Lock is this computer's: the server has one of its own, which need not agree. So a key of the number pad is sent as
// what it means here (a digit, or with Num Lock off or Shift down the key printed under it), and Num Lock is not sent.
// 0: nothing is sent.
static uint32 key_for_server(uint32 keycode, int32 modifiers)
{
	const bool digits = (modifiers & B_NUM_LOCK) != 0 && (modifiers & B_SHIFT_KEY) == 0;
	switch (keycode) {
		case VK_NUMLOCK:	return 0;
		case VK_NUMPAD0:	return digits ? VK_KEY_0 : VK_INSERT|KBDEXT;
		case VK_NUMPAD1:	return digits ? VK_KEY_1 : VK_END|KBDEXT;
		case VK_NUMPAD2:	return digits ? VK_KEY_2 : VK_DOWN|KBDEXT;
		case VK_NUMPAD3:	return digits ? VK_KEY_3 : VK_NEXT|KBDEXT;
		case VK_NUMPAD4:	return digits ? VK_KEY_4 : VK_LEFT|KBDEXT;
		case VK_NUMPAD5:	return digits ? VK_KEY_5 : 0;
		case VK_NUMPAD6:	return digits ? VK_KEY_6 : VK_RIGHT|KBDEXT;
		case VK_NUMPAD7:	return digits ? VK_KEY_7 : VK_HOME|KBDEXT;
		case VK_NUMPAD8:	return digits ? VK_KEY_8 : VK_UP|KBDEXT;
		case VK_NUMPAD9:	return digits ? VK_KEY_9 : VK_PRIOR|KBDEXT;
		case VK_DECIMAL:	return digits ? VK_OEM_PERIOD : VK_DELETE|KBDEXT;
		default:			return keycode;
	}
}


RDPWindow::RDPWindow(BRect frame, const char* title, freerdp *inst)
	: BWindow(BRect(frame.left, frame.top, frame.right - 1, frame.bottom - 1), title,
		B_TITLED_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL, B_NOT_RESIZABLE | B_NOT_ZOOMABLE)
{
	view = new RDPView(Bounds(), frame.Width(), frame.Height());
	AddChild(view);
	
	SetInstance(inst);

	be_clipboard->StartWatching(this);

	SetPulseRate(100000);
}

RDPWindow::~RDPWindow()
{
	be_clipboard->StopWatching(this);
}

#undef DispatchMessage

// Every key goes to the server. Left to BWindow, the ones pressed with Haiku's shortcut key are kept here: copy, paste,
// cut and select all are never sent, and Q ends the program.
void
RDPWindow::DispatchMessage(BMessage* message, BHandler* handler)
{
	switch (message->what) {
		case B_KEY_DOWN:
		case B_UNMAPPED_KEY_DOWN:
		case B_KEY_UP:
		case B_UNMAPPED_KEY_UP:
			MessageReceived(message);
			break;
		default:
			BWindow::DispatchMessage(message, handler);
			break;
	}
}

void
RDPWindow::MessageReceived(BMessage *message)
{
	switch (message->what)
	{
		case B_UNMAPPED_KEY_DOWN:
		case B_KEY_DOWN:
		{
			rdpInput* input = instance->input;

			int32 key, modifiers = 0;
			message->FindInt32("key", &key);
			message->FindInt32("modifiers", &modifiers);

			// (a key that repeats stays what it was when it went down, and is let go of as that)
			DWORD scancode;
			std::map<int32, DWORD>::iterator held = heldKeys.find(key);
			if (held != heldKeys.end())
				scancode = held->second;
			else {
				uint32 keycode = key_for_server(haiku_scan_codes[(uint8)key-1], modifiers);
				scancode = keycode == 0 ? 0
					: GetVirtualScanCodeFromVirtualKeyCode(keycode, input->context->settings->KeyboardType);
			}

			if (scancode) {
				freerdp_input_send_keyboard_event_ex(input, TRUE, scancode);
				heldKeys[key] = scancode;
			}

			break;
		}
		case B_UNMAPPED_KEY_UP:
		case B_KEY_UP:
		{
			int32 key;
			message->FindInt32("key",&key);

			std::map<int32, DWORD>::iterator held = heldKeys.find(key);
			if (held != heldKeys.end()) {
				freerdp_input_send_keyboard_event_ex(instance->input, FALSE, held->second);
				heldKeys.erase(held);
			}

			break;
		}
		case B_MOUSE_WHEEL_CHANGED:
			{
				rdpInput* input = instance->input;
		 		BPoint pos = view->ToRemote(view->GetLastMousePos());

			 	float shift=0;
				UINT16 flags;

			 	flags = PTR_FLAGS_WHEEL;

			 	if(message->FindFloat("be:wheel_delta_y",&shift)==B_OK) {
		        	if(shift<0) {
						flags |= 0x0078;
		        	}
					if(shift>0) {
						flags |= PTR_FLAGS_WHEEL_NEGATIVE | 0x0088;
			        }
				}
				input->MouseEvent(input, flags, pos.x, pos.y);
				break;
			}
		case B_CLIPBOARD_CHANGED:
			{
				HaikuContext *hfc = (HaikuContext*)instance->context;

				BMessage *clip = NULL;
				const char *data = NULL;
				ssize_t size = 0;

				if(be_clipboard->Lock())
				{
					if((clip = be_clipboard->Data()))
					{
						if (clip->FindData("text/plain", B_MIME_TYPE, (const void**)&data, &size) == B_OK)
						{
							if (data != NULL && size > 0)
							{
								BString textString(data, size);
								UINT32 formatId = ClipboardRegisterFormat(hfc->clipboard, "UTF8_STRING");
								ClipboardSetData(hfc->clipboard, formatId, textString.String(), textString.Length() + 1);
							}
							else
							{
								ClipboardEmpty(hfc->clipboard);
							}

							haiku_cliprdr_send_client_format_list(hfc->cliprdr);
						}
					}
					be_clipboard->Unlock();
				}
				break;
			}
		default:
			BWindow::MessageReceived(message);
			break;
	}
}


// A key still down when another window comes to the front is let go of there, out of sight of this one (Alt, after a
// shortcut that opens a program): the server is told it is up, or it goes on holding it.
void
RDPWindow::WindowActivated(bool active)
{
	BWindow::WindowActivated(active);
	if (active)
		return;
	for (const auto& held : heldKeys)
		freerdp_input_send_keyboard_event_ex(instance->input, FALSE, held.second);
	heldKeys.clear();
}


void
RDPWindow::SetInstance(freerdp *inst)
{
	instance = inst;
	view->SetInstance(inst);
}

bool
RDPWindow::QuitRequested()
{
	freerdp_abort_connect(instance);
	return false;
}
