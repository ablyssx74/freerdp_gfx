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

#ifndef FREERDP_CLIENT_HAIKU_FREERDP_H
#define FREERDP_CLIENT_HAIKU_FREERDP_H

extern "C" {
#include <freerdp/freerdp.h>
#include <freerdp/constants.h>
#include <freerdp/error.h>
#include <freerdp/client.h>
#include <freerdp/gdi/gdi.h>
#include <freerdp/client/cmdline.h>
#include <freerdp/client/cliprdr.h>
#include <freerdp/client/channels.h>
#include <freerdp/channels/channels.h>
#include <freerdp/log.h>

#include <winpr/crt.h>
#include <winpr/input.h>
#include <winpr/string.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/user.h>
}

class RDPWindow;

struct haiku_context
{
	// first: FreeRDP's client library treats the context as one of these
	rdpClientContext common;

	RDPWindow *window;

	CliprdrClientContext* cliprdr;
	UINT32 requestedFormatId;
	// the text last taken from the server, so that it is not announced back to it
	char* clipboardFromServer;
};
typedef struct haiku_context HaikuContext;

#endif // FREERDP_CLIENT_HAIKU_FREERDP_H
