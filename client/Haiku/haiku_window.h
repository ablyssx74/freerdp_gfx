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

#ifndef FREERDP_CLIENT_HAIKU_WINDOW_H
#define FREERDP_CLIENT_HAIKU_WINDOW_H

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <Window.h>
#include <View.h>
#include <OS.h>

#include <map>

#include "haiku_freerdp.h"
#include "haiku_view.h"

// winpr, after Windows, makes this name a macro
#undef DispatchMessage

class RDPWindow : public BWindow {
	public:
						RDPWindow(BRect rect, const char* name, freerdp *instance);
		virtual			~RDPWindow();

		virtual void 	MessageReceived(BMessage *message);
		virtual void	DispatchMessage(BMessage* message, BHandler* handler);
		virtual void	WindowActivated(bool active);
		bool			QuitRequested();
		
		void 			SetInstance(freerdp *instance);
		
		RDPView			*view;
	private:
		freerdp 		*instance;
		// the keys down here (by Haiku's number for them), and what each was sent to the server as
		std::map<int32, DWORD>	heldKeys;
};

#endif // FREERDP_CLIENT_HAIKU_WINDOW_H


