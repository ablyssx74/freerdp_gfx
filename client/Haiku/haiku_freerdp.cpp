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

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sched.h>

#include "haiku_freerdp.h"
#include "haiku_window.h"
#include "haiku_view.h"
#include "haiku_clipboard.h"

#include <Application.h>
#include <Window.h>
#include <SupportDefs.h>
#include <Bitmap.h>
#include <Screen.h>
#include <View.h>
#include <Rect.h>

#include <freerdp/gdi/gfx.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/client/rdpgfx.h>

#define TAG CLIENT_TAG("haiku")

static void haiku_OnChannelConnectedEventHandler(void* context, ChannelConnectedEventArgs* e)
{
	rdpSettings* settings;
	HaikuContext* hfc;

	if (!context || !e)
	{
		WLog_FATAL(TAG, "%s(context=%p, EventArgs=%p", __FUNCTION__, context, (void*)e);
		return;
	}

	hfc = (HaikuContext*)context;

	if (strcmp(e->name, CLIPRDR_SVC_CHANNEL_NAME) == 0)
		haiku_cliprdr_init(hfc, (CliprdrClientContext*)e->pInterface);
	else if (strcmp(e->name, RDPGFX_DVC_CHANNEL_NAME) == 0)
		// the graphics pipeline is drawn into the same picture as everything else
		gdi_graphics_pipeline_init(((rdpContext*)context)->gdi, (RdpgfxClientContext*)e->pInterface);
}

static void haiku_OnChannelDisconnectedEventHandler(void* context,
                                                      ChannelDisconnectedEventArgs* e)
{
	rdpSettings* settings;
	HaikuContext* hfc;

	if (!context || !e)
	{
		WLog_FATAL(TAG, "%s(context=%p, EventArgs=%p", __FUNCTION__, context, (void*)e);
		return;
	}

	hfc = (HaikuContext*)context;

	if (strcmp(e->name, CLIPRDR_SVC_CHANNEL_NAME) == 0)
		haiku_cliprdr_uninit(hfc, (CliprdrClientContext*)e->pInterface);
	else if (strcmp(e->name, RDPGFX_DVC_CHANNEL_NAME) == 0)
		gdi_graphics_pipeline_uninit(((rdpContext*)context)->gdi, (RdpgfxClientContext*)e->pInterface);
}

static int haiku_logon_error_info(freerdp* instance, UINT32 data, UINT32 type)
{
	const char* str_data = freerdp_get_logon_error_info_data(data);
	const char* str_type = freerdp_get_logon_error_info_type(type);

	if (!instance || !instance->context)
		return -1;

	WLog_INFO(TAG, "Logon Error Info %s [%s]", str_data, str_type);
	return 1;
}

static BOOL haiku_begin_paint(rdpContext* context)
{
	rdpGdi* gdi = context->gdi;
	gdi->primary->hdc->hwnd->invalid->null = TRUE;
	return TRUE;
}

static BOOL haiku_end_paint(rdpContext* context)
{
	HaikuContext* h_context = (HaikuContext*)context;
	rdpGdi* gdi = context->gdi;

	if(h_context->window == NULL)
		return TRUE;

	if (gdi->primary->hdc->hwnd->invalid->null)
		return TRUE;

	char* data = (char*)h_context->window->view->GetBuffer();

	int x = gdi->primary->hdc->hwnd->invalid->x;
	int y = gdi->primary->hdc->hwnd->invalid->y;
	int w = gdi->primary->hdc->hwnd->invalid->w;
	int h = gdi->primary->hdc->hwnd->invalid->h;

	for (int i = 0; i < h; i++)
	{
		memcpy(data + ((i + y) * (gdi->width * GetBytesPerPixel(
			gdi->dstFormat))) + x * GetBytesPerPixel(gdi->dstFormat),
			gdi->primary_buffer + ((i + y) * (gdi->width *
			GetBytesPerPixel(gdi->dstFormat))) + x * GetBytesPerPixel(gdi->dstFormat),
			w * GetBytesPerPixel(gdi->dstFormat));
	}

	h_context->window->view->Paint();

	return TRUE;
}

// The window's size for a scaled picture: what /smart-sizing:WxH asks for, or else the server's shape within four fifths of
// this screen.
static void haiku_size_scaled_window(RDPWindow* window, rdpSettings* settings, int width, int height)
{
	float w = settings->SmartSizingWidth, h = settings->SmartSizingHeight;
	if (w <= 0 || h <= 0) {
		BScreen screen;
		float scale = min_c((screen.Frame().Width() + 1) * 0.8f / width, (screen.Frame().Height() + 1) * 0.8f / height);
		if (scale > 1)
			scale = 1;
		w = width * scale;
		h = height * scale;
	}
	window->ResizeTo((int)w - 1, (int)h - 1);
}

// The server's screen has another size than was asked for (the graphics pipeline reports it): the picture and the window follow.
static BOOL haiku_desktop_resize(rdpContext* context)
{
	HaikuContext* h_context = (HaikuContext*)context;
	int width = context->settings->DesktopWidth;
	int height = context->settings->DesktopHeight;

	if (h_context->window == NULL || !h_context->window->Lock())
		return gdi_resize(context->gdi, width, height);

	BOOL done = gdi_resize(context->gdi, width, height);
	if (done)
	{
		h_context->window->view->SetBufferSize(width, height);
		if (!context->settings->SmartSizing)
			h_context->window->ResizeTo(width - 1, height - 1);
		else if (!context->settings->Fullscreen)
			haiku_size_scaled_window(h_context->window, context->settings, width, height);
		h_context->window->view->Invalidate();
	}
	h_context->window->Unlock();
	return done;
}

static BOOL haiku_pre_connect(freerdp* instance)
{
	int rc;
	rdpSettings* settings;

	if (!instance)
		return FALSE;

	settings = instance->settings;

	if (!settings)
		return FALSE;

	settings->OrderSupport[NEG_DSTBLT_INDEX] = TRUE;
	settings->OrderSupport[NEG_PATBLT_INDEX] = TRUE;
	settings->OrderSupport[NEG_SCRBLT_INDEX] = TRUE;
	settings->OrderSupport[NEG_OPAQUE_RECT_INDEX] = TRUE;
	settings->OrderSupport[NEG_DRAWNINEGRID_INDEX] = FALSE;
	settings->OrderSupport[NEG_MULTIDSTBLT_INDEX] = FALSE;
	settings->OrderSupport[NEG_MULTIPATBLT_INDEX] = FALSE;
	settings->OrderSupport[NEG_MULTISCRBLT_INDEX] = FALSE;
	settings->OrderSupport[NEG_MULTIOPAQUERECT_INDEX] = TRUE;
	settings->OrderSupport[NEG_MULTI_DRAWNINEGRID_INDEX] = FALSE;
	settings->OrderSupport[NEG_LINETO_INDEX] = TRUE;
	settings->OrderSupport[NEG_POLYLINE_INDEX] = TRUE;
	settings->OrderSupport[NEG_MEMBLT_INDEX] = TRUE;
	settings->OrderSupport[NEG_MEM3BLT_INDEX] = FALSE;
	settings->OrderSupport[NEG_SAVEBITMAP_INDEX] = FALSE;
	settings->OrderSupport[NEG_GLYPH_INDEX_INDEX] = FALSE;
	settings->OrderSupport[NEG_FAST_INDEX_INDEX] = FALSE;
	settings->OrderSupport[NEG_FAST_GLYPH_INDEX] = FALSE;
	settings->OrderSupport[NEG_POLYGON_SC_INDEX] = FALSE;
	settings->OrderSupport[NEG_POLYGON_CB_INDEX] = FALSE;
	settings->OrderSupport[NEG_ELLIPSE_SC_INDEX] = FALSE;
	settings->OrderSupport[NEG_ELLIPSE_CB_INDEX] = FALSE;

	PubSub_SubscribeChannelConnected(instance->context->pubSub, haiku_OnChannelConnectedEventHandler);
	PubSub_SubscribeChannelDisconnected(instance->context->pubSub, haiku_OnChannelDisconnectedEventHandler);

	if (settings->Fullscreen)
	{
		BScreen screen;
		settings->DesktopWidth = (UINT32) screen.Frame().right + 1;
		settings->DesktopHeight = (UINT32) screen.Frame().bottom + 1;
	}

	if (!freerdp_client_load_addins(instance->context->channels, instance->settings))
		return FALSE;

	return TRUE;
}

static BOOL haiku_post_connect(freerdp* instance)
{
	rdpGdi* gdi;
	rdpContext* context;
	rdpSettings* settings;

	context = ((rdpContext*) instance->context);

	HaikuContext* h_context = (HaikuContext*)context;

	if (!gdi_init(instance, PIXEL_FORMAT_BGRA32))
		return FALSE;

	gdi = instance->context->gdi;
	settings = instance->settings;

	instance->update->BeginPaint = haiku_begin_paint;
	instance->update->EndPaint = haiku_end_paint;
	instance->update->DesktopResize = haiku_desktop_resize;

	if (h_context->window == NULL)
	{
		char wndTitle[256]={"FreeRDP"};

		BRect rect = BRect(50, 50, 50 + gdi->width, 50 + gdi->height);

		if (settings->Fullscreen)
			rect = BRect(0, 0, gdi->width, gdi->height);
		
		if (settings->WindowTitle != NULL)
			snprintf(wndTitle, 255, "%s", settings->WindowTitle);
		else if (settings->ServerPort == 3389)
			snprintf(wndTitle, 255, "FreeRDP: %s", settings->ServerHostname);
		else
			snprintf(wndTitle, 255, "FreeRDP: %S:%u", settings->ServerHostname, settings->ServerPort);

		h_context->window = new RDPWindow(rect, wndTitle, instance);
		if (settings->SmartSizing)
		{
			RDPView* view = h_context->window->view;
			view->SetFlags(view->Flags() | B_FULL_UPDATE_ON_RESIZE);
			view->SetViewColor(B_TRANSPARENT_COLOR);
			if (!settings->Fullscreen)
			{
				h_context->window->SetFlags(h_context->window->Flags() & ~(B_NOT_RESIZABLE | B_NOT_ZOOMABLE));
				haiku_size_scaled_window(h_context->window, settings, gdi->width, gdi->height);
			}
		}
		h_context->window->Show();
	}
	return TRUE;
}

static void haiku_post_disconnect(freerdp* instance)
{
	rdpContext* context;

	if (!instance)
		return;

	if (!instance->context)
		return;

	context = (rdpContext*) instance->context;
	HaikuContext* h_context = (HaikuContext*)context;

	if (h_context->window != NULL)
	{
		h_context->window->Lock();
		h_context->window->Quit();
	}

	gdi_free(instance);
}

static DWORD WINAPI haiku_haiku_app_thread_proc(LPVOID arg)
{
	BApplication app("application/x-vnd.freerdp");
	*(BOOL*)arg = TRUE;
	app.Run();

	ExitThread(0);
	return 0;
}


static DWORD WINAPI haiku_client_thread_proc(LPVOID arg)
{
	rdpContext* context = (rdpContext*)arg;
	freerdp* instance = context->instance;
	DWORD nCount;
	DWORD status;
	HANDLE handles[64];

	if (!freerdp_connect(instance))
	{
		WLog_ERR(TAG, "connection failure");
		return 0;
	}

	while (!freerdp_shall_disconnect(instance))
	{
		nCount = freerdp_get_event_handles(instance->context, &handles[0], 64);

		if (nCount == 0)
		{
			WLog_ERR(TAG, "%s: freerdp_get_event_handles failed", __FUNCTION__);
			break;
		}

		status = WaitForMultipleObjects(nCount, handles, FALSE, INFINITE);

		if (status == WAIT_FAILED)
		{
			WLog_ERR(TAG, "%s: WaitForMultipleObjects failed with %" PRIu32"", __FUNCTION__,
			         status);
			break;
		}

		if (!freerdp_check_event_handles(instance->context))
		{
			if (client_auto_reconnect(instance))
				continue;
			else
			{
				if (freerdp_error_info(instance) == 0)
					status = 42;
			}

			if (freerdp_get_last_error(instance->context) == FREERDP_ERROR_SUCCESS)
				WLog_ERR(TAG, "Failed to check FreeRDP file descriptor");

			break;
		}
	}

	freerdp_disconnect(instance);
	ExitThread(0);
	return 0;
}


static BOOL haiku_client_new(freerdp* instance, rdpContext* context)
{
	HaikuContext* h_context = (HaikuContext*)context;

	if (!instance || !context)
		return FALSE;

	instance->PreConnect = haiku_pre_connect;
	instance->PostConnect = haiku_post_connect;
	instance->PostDisconnect = haiku_post_disconnect;
	instance->Authenticate = client_cli_authenticate;
	instance->GatewayAuthenticate = client_cli_gw_authenticate;
	instance->VerifyCertificateEx = client_cli_verify_certificate_ex;
	instance->VerifyChangedCertificateEx = client_cli_verify_changed_certificate_ex;
	instance->PresentGatewayMessage = client_cli_present_gateway_message;
	instance->LogonErrorInfo = haiku_logon_error_info;

	h_context->window = NULL;

	return TRUE;
}


static int RdpClientEntry(RDP_CLIENT_ENTRY_POINTS* pEntryPoints)
{
	ZeroMemory(pEntryPoints, sizeof(RDP_CLIENT_ENTRY_POINTS));
	pEntryPoints->Version = RDP_CLIENT_INTERFACE_VERSION;
	pEntryPoints->Size = sizeof(RDP_CLIENT_ENTRY_POINTS_V1);
	pEntryPoints->ContextSize = sizeof(HaikuContext);
	pEntryPoints->ClientNew = haiku_client_new;
	return 0;
}


int main(int argc, char* argv[])
{
	int rc = -1;
	int status;
	HANDLE appThread, clientThread;
	RDP_CLIENT_ENTRY_POINTS clientEntryPoints;
	rdpContext* context;
	rdpSettings* settings;
	BOOL appThreadReady = FALSE;

	RdpClientEntry(&clientEntryPoints);
	context = freerdp_client_context_new(&clientEntryPoints);

	if (!context)
		goto fail;

	settings = context->settings;

	status = freerdp_client_settings_parse_command_line(settings, argc, argv, FALSE);
	if (status)
	{
		rc = freerdp_client_settings_command_line_status_print(settings, status, argc, argv);
		goto fail;
	}

	if (!(appThread = CreateThread(NULL, 0, haiku_haiku_app_thread_proc, &appThreadReady, 0, NULL)))
		WLog_ERR(TAG, "Failed to create app thread");

	while (!appThreadReady)
		sched_yield();

	if (freerdp_client_start(context) != 0)
		goto fail;

	if (!(clientThread = CreateThread(NULL, 0, haiku_client_thread_proc, context, 0, NULL)))
		WLog_ERR(TAG, "Failed to create client thread");
	else
		WaitForSingleObject(clientThread, INFINITE);

	if (freerdp_client_stop(context) != 0)
		rc = -1;
	else
		rc = 0;

fail:
	freerdp_client_context_free(context);
	return rc;
}
