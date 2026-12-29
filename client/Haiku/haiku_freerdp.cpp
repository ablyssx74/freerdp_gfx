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
#include <termios.h>
#include <unistd.h>

#include "haiku_freerdp.h"
// winpr, after Windows, makes this name a macro: not for Haiku's classes, included from here on
#undef DispatchMessage
#include "haiku_window.h"
#include "haiku_view.h"
#include "haiku_clipboard.h"

#include <Application.h>
#include <Window.h>
#include <SupportDefs.h>
#include <Bitmap.h>
#include <Screen.h>
#include <View.h>
#include <Alert.h>
#include <Rect.h>

#include "haiku_connect.h"

#include <String.h>

#include <freerdp/gdi/gfx.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/client/rdpgfx.h>

#define TAG CLIENT_TAG("haiku")

// Set once the server has sent a picture, or opened the channel for one: the sign-in was accepted.
static bool haiku_signed_in = false;

// Reads one line from the Terminal, without showing it when hidden.
static char* haiku_ask(const char* what, bool hidden)
{
	struct termios shown, silent;
	char line[512];

	fprintf(stderr, "%s: ", what);
	fflush(stderr);

	bool restore = hidden && tcgetattr(STDIN_FILENO, &shown) == 0;
	if (restore) {
		silent = shown;
		silent.c_lflag &= ~ECHO;
		tcsetattr(STDIN_FILENO, TCSAFLUSH, &silent);
	}

	char* read = fgets(line, sizeof(line), stdin);

	if (restore) {
		tcsetattr(STDIN_FILENO, TCSAFLUSH, &shown);
		fputc('\n', stderr);
	}
	if (read == NULL)
		return NULL;

	line[strcspn(line, "\r\n")] = '\0';
	char* answer = _strdup(line);
	memset(line, 0, sizeof(line));
	return answer;
}

// FreeRDP asks for a password itself only with network level authentication. A server without it, such as KDE's, is sent
// an empty one and ends the session, so ask before connecting. False if there is no answer.
static bool haiku_ask_credentials(rdpSettings* settings)
{
	if (!isatty(STDIN_FILENO) || settings->CredentialsFromStdin || settings->SmartcardLogon || settings->PasswordHash != NULL
		|| (settings->Password != NULL && settings->Password[0] != '\0'))
		return true;

	if (settings->Username == NULL || settings->Username[0] == '\0') {
		free(settings->Username);
		if ((settings->Username = haiku_ask("User name", false)) == NULL)
			return false;
	}

	free(settings->Password);
	return (settings->Password = haiku_ask("Password", true)) != NULL;
}

// set for a session of the connection window, which says itself how the session went
static bool haiku_in_session = false;

static void haiku_tell(const char* message)
{
	fprintf(stderr, "%s\n", message);
	if (haiku_in_session)
		return;
	(new BAlert("FreeRDP", message, "OK", NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT))->Go();
}

// how the connection went, for the window that started this session
static int haiku_result = HAIKU_SESSION_OK;

static bool haiku_fingerprint_is_pem(DWORD flags)
{
#ifdef VERIFY_CERT_FLAG_FP_IS_PEM
	return (flags & VERIFY_CERT_FLAG_FP_IS_PEM) != 0;
#else
	return false;
#endif
}

// A session started by the connection window has no Terminal to ask in.
static DWORD haiku_ask_trust(const char* question)
{
	BAlert* alert = new BAlert("certificate", question, "Cancel", "Only this time", "Trust", B_WIDTH_AS_USUAL,
		B_WARNING_ALERT);
	alert->SetShortcut(0, B_ESCAPE);
	switch (alert->Go()) {
		case 2:
			return 1;
		case 1:
			return 2;
		default:
			return 0;
	}
}

static DWORD haiku_verify_certificate(freerdp* instance, const char* host, UINT16 port, const char* common_name,
	const char* subject, const char* issuer, const char* fingerprint, DWORD flags)
{
	BString question;
	question << "The certificate of " << host << " is not known.\n\nName: " << common_name << "\nIssued by: " << issuer;
	if (!haiku_fingerprint_is_pem(flags))
		question << "\nFingerprint: " << fingerprint;
	question << "\n\nConnect to it?";
	return haiku_ask_trust(question.String());
}

static DWORD haiku_verify_changed_certificate(freerdp* instance, const char* host, UINT16 port, const char* common_name,
	const char* subject, const char* issuer, const char* fingerprint, const char* old_subject, const char* old_issuer,
	const char* old_fingerprint, DWORD flags)
{
	BString question;
	question << "The certificate of " << host << " HAS CHANGED since the last connection. Someone may be in between, or "
		"the server was set up anew.\n\nName: " << common_name << "\nIssued by: " << issuer;
	if (!haiku_fingerprint_is_pem(flags))
		question << "\nNew fingerprint: " << fingerprint;
	question << "\n\nConnect to it?";
	return haiku_ask_trust(question.String());
}

// the password of such a session comes on standard input
static bool haiku_read_password(rdpSettings* settings)
{
	char line[512];
	if (fgets(line, sizeof(line), stdin) == NULL)
		return false;
	line[strcspn(line, "\r\n")] = '\0';
	bool set = freerdp_settings_set_string(settings, FreeRDP_Password, line);
	memset(line, 0, sizeof(line));
	return set;
}

// the connection, and set once its thread has finished with it
static freerdp* haiku_instance = NULL;
static HANDLE haiku_client_done = NULL;

// Haiku asks every program to quit before it restarts or shuts down, and gives up if one says no, as a window of this one
// does: closing it only ends the connection, and the program leaves when that is over. So answer for the program here.
class HaikuApp : public BApplication {
public:
	HaikuApp() : BApplication("application/x-vnd.freerdp") {}

	virtual bool QuitRequested()
	{
		if (haiku_instance != NULL) {
			freerdp_abort_connect(haiku_instance);
			// let the connection's thread close its window first; not for ever
			WaitForSingleObject(haiku_client_done, 3000);
		}
		return true;
	}
};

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
	{
		// the graphics pipeline is drawn into the same picture as everything else
		haiku_signed_in = true;
		gdi_graphics_pipeline_init(((rdpContext*)context)->gdi, (RdpgfxClientContext*)e->pInterface);
	}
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
	haiku_signed_in = true;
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
	// as small as the user likes, but never gone
	window->SetSizeLimits(159, 32767, 119, 32767);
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

// Where /f goes: /monitors:0 is the left (or top) monitor, /monitors:1 the next one; without it, the main screen.
// V\OS has a screen for each monitor. Haiku has one screen, which two monitors combined into one wide or tall desktop share.
static BRect haiku_fullscreen_frame(rdpSettings* settings)
{
	BScreen screen;
	BRect frame = screen.Frame();
	if (settings->NumMonitorIds == 0)
		return frame;

	const UINT32* ids = settings->MonitorIds;
	if (ids == NULL)
		return frame;

	BRect monitors[8];
	uint32 count = 0;
	BScreen each;
	do {
		// kept in order from the left, then from the top
		BRect one = each.Frame();
		uint32 at = count++;
		for (; at > 0 && (one.left < monitors[at - 1].left
				|| (one.left == monitors[at - 1].left && one.top < monitors[at - 1].top)); at--)
			monitors[at] = monitors[at - 1];
		monitors[at] = one;
	} while (count < 8 && each.SetToNext() == B_OK);

	if (count > 1)
		return *ids < count ? monitors[*ids] : frame;

	display_mode mode;
	if (*ids > 1 || screen.GetMode(&mode) != B_OK)
		return frame;

	if (mode.virtual_width == 2 * mode.timing.h_display)
	{
		frame.left += *ids * mode.timing.h_display;
		frame.right = frame.left + mode.timing.h_display - 1;
	}
	else if (mode.virtual_height == 2 * mode.timing.v_display)
	{
		frame.top += *ids * mode.timing.v_display;
		frame.bottom = frame.top + mode.timing.v_display - 1;
	}
	return frame;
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
		BRect frame = haiku_fullscreen_frame(settings);
		settings->DesktopWidth = (UINT32) frame.Width() + 1;
		settings->DesktopHeight = (UINT32) frame.Height() + 1;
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
		{
			rect = haiku_fullscreen_frame(settings);
			rect.right = rect.left + gdi->width;
			rect.bottom = rect.top + gdi->height;
		}
		
		if (settings->WindowTitle != NULL)
			snprintf(wndTitle, 255, "%s", settings->WindowTitle);
		else if (settings->ServerPort == 3389)
			snprintf(wndTitle, 255, "FreeRDP: %s", settings->ServerHostname);
		else
			snprintf(wndTitle, 255, "FreeRDP: %S:%u", settings->ServerHostname, settings->ServerPort);

		h_context->window = new RDPWindow(rect, wndTitle, instance);
		// no border to reach over onto the other monitor
		if (settings->Fullscreen)
			h_context->window->SetLook(B_NO_BORDER_WINDOW_LOOK);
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
		// the window is gone already if the program was told to quit and did not wait long enough
		if (h_context->window->Lock())
			h_context->window->Quit();
	}

	gdi_free(instance);
}

static DWORD WINAPI haiku_haiku_app_thread_proc(LPVOID arg)
{
	HaikuApp app;
	*(BOOL*)arg = TRUE;
	app.Run();

	ExitThread(0);
	return 0;
}


static DWORD haiku_client_run(LPVOID arg)
{
	rdpContext* context = (rdpContext*)arg;
	freerdp* instance = context->instance;
	DWORD nCount;
	DWORD status;
	HANDLE handles[64];

	if (!freerdp_connect(instance))
	{
		WLog_ERR(TAG, "connection failure");
		switch (freerdp_get_last_error(context)) {
			case FREERDP_ERROR_AUTHENTICATION_FAILED:
			case FREERDP_ERROR_CONNECT_LOGON_FAILURE:
			case FREERDP_ERROR_CONNECT_WRONG_PASSWORD:
			case FREERDP_ERROR_CONNECT_ACCESS_DENIED:
				haiku_tell("Sign-in failed: check the user name and password.");
				haiku_result = HAIKU_SESSION_SIGN_IN_FAILED;
				break;
			case FREERDP_ERROR_CONNECT_CANCELLED:
				break;
			default:
				haiku_result = HAIKU_SESSION_NO_CONNECTION;
				break;
		}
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

		// Not INFINITE: what the server sends along with the end of the sign-in has already been read from the socket and
		// waits inside FreeRDP, so the socket never wakes this for it. The server waits for the answer, and the window
		// stayed black.
		status = WaitForMultipleObjects(nCount, handles, FALSE, 100);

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

	// KDE's server checks the password after the connection is made, and ends the session when it is wrong. It says no more
	// than that an administrator did it, so go by that happening before there was anything to see.
	bool refused = !haiku_signed_in && freerdp_error_info(instance) == ERRINFO_RPC_INITIATED_DISCONNECT;

	freerdp_disconnect(instance);
	if (refused)
		haiku_result = HAIKU_SESSION_SIGN_IN_FAILED;
	if (refused)
		haiku_tell("Sign-in failed: the server ended the session at once. Check the user name and password.");
	return 0;
}

static DWORD WINAPI haiku_client_thread_proc(LPVOID arg)
{
	haiku_client_run(arg);
	SetEvent(haiku_client_done);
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

	// without options: ask in a window where to connect
	if (argc == 1)
		return haiku_connect_window(argv[0]);
	const bool session = getenv(HAIKU_SESSION_VARIABLE) != NULL;
	haiku_in_session = session;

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

	if (session) {
		if (!haiku_read_password(settings))
			goto fail;
		context->instance->VerifyCertificateEx = haiku_verify_certificate;
		context->instance->VerifyChangedCertificateEx = haiku_verify_changed_certificate;
	} else if (settings->ServerHostname != NULL && !haiku_ask_credentials(settings))
		goto fail;

	haiku_client_done = CreateEvent(NULL, TRUE, FALSE, NULL);
	haiku_instance = context->instance;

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
		rc = haiku_result;

fail:
	freerdp_client_context_free(context);
	return rc;
}
