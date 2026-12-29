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
#include <Rect.h>

#include <freerdp/channels/rdpgfx.h>
#include "haiku_gpu.h"
#include "haiku_connect.h"

#include <Alert.h>
#include <String.h>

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
	const char* password = freerdp_settings_get_string(settings, FreeRDP_Password);
	if (!isatty(STDIN_FILENO) || freerdp_settings_get_bool(settings, FreeRDP_CredentialsFromStdin)
		|| freerdp_settings_get_bool(settings, FreeRDP_SmartcardLogon)
		|| freerdp_settings_get_string(settings, FreeRDP_PasswordHash) != NULL
		|| (password != NULL && password[0] != '\0'))
		return true;

	const char* user = freerdp_settings_get_string(settings, FreeRDP_Username);
	if (user == NULL || user[0] == '\0') {
		char* answer = haiku_ask("User name", false);
		bool set = answer != NULL && freerdp_settings_set_string(settings, FreeRDP_Username, answer);
		free(answer);
		if (!set)
			return false;
	}

	char* answer = haiku_ask("Password", true);
	bool set = answer != NULL && freerdp_settings_set_string(settings, FreeRDP_Password, answer);
	if (answer != NULL)
		memset(answer, 0, strlen(answer));
	free(answer);
	return set;
}

// This program is run from a Terminal, so problems are reported there and not in an alert.
static void haiku_tell(const char* message)
{
	fprintf(stderr, "%s\n", message);
}

// how the connection went, for the window that started this session
static int haiku_result = HAIKU_SESSION_OK;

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
	if ((flags & VERIFY_CERT_FLAG_FP_IS_PEM) == 0)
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
	if ((flags & VERIFY_CERT_FLAG_FP_IS_PEM) == 0)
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
			freerdp_abort_connect_context(haiku_instance->context);
			// let the connection's thread close its window first; not for ever
			WaitForSingleObject(haiku_client_done, 3000);
		}
		return true;
	}
};

static void haiku_OnChannelConnectedEventHandler(void* context, const ChannelConnectedEventArgs* e)
{
	if (!context || !e)
		return;

	if (strcmp(e->name, CLIPRDR_SVC_CHANNEL_NAME) == 0)
		haiku_cliprdr_init((HaikuContext*)context, (CliprdrClientContext*)e->pInterface);
	else {
		if (strcmp(e->name, RDPGFX_DVC_CHANNEL_NAME) == 0)
			haiku_signed_in = true;
		// FreeRDP's own handler draws the graphics pipeline into the same picture as everything else
		freerdp_client_OnChannelConnectedEventHandler(context, e);
		// ... and where the machine has NVIDIA's video decoder, the card takes the video from it
		if (strcmp(e->name, RDPGFX_DVC_CHANNEL_NAME) == 0) {
			HaikuContext* h_context = (HaikuContext*)context;
			if (h_context->window != NULL && h_context->window->view != NULL)
				haiku_gpu_attach((RdpgfxClientContext*)e->pInterface, h_context->window->view);
		}
	}
}

static void haiku_OnChannelDisconnectedEventHandler(void* context, const ChannelDisconnectedEventArgs* e)
{
	if (!context || !e)
		return;

	if (strcmp(e->name, CLIPRDR_SVC_CHANNEL_NAME) == 0)
		haiku_cliprdr_uninit((HaikuContext*)context, (CliprdrClientContext*)e->pInterface);
	else {
		if (strcmp(e->name, RDPGFX_DVC_CHANNEL_NAME) == 0)
			haiku_gpu_detach();
		freerdp_client_OnChannelDisconnectedEventHandler(context, e);
	}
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

	// the card draws the video; what is in the processor's picture would only be drawn over it
	if (haiku_gpu_active())
		return TRUE;

	h_context->window->view->CopyIn(gdi->primary_buffer, gdi->stride,
		gdi->primary->hdc->hwnd->invalid->x, gdi->primary->hdc->hwnd->invalid->y,
		gdi->primary->hdc->hwnd->invalid->w, gdi->primary->hdc->hwnd->invalid->h);
	h_context->window->view->Paint();

	return TRUE;
}

// The window's size for a scaled picture: what /smart-sizing:WxH asks for, or else the server's shape within four fifths of
// this screen.
static void haiku_size_scaled_window(RDPWindow* window, rdpSettings* settings, int width, int height)
{
	float w = freerdp_settings_get_uint32(settings, FreeRDP_SmartSizingWidth);
	float h = freerdp_settings_get_uint32(settings, FreeRDP_SmartSizingHeight);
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
	int width = freerdp_settings_get_uint32(context->settings, FreeRDP_DesktopWidth);
	int height = freerdp_settings_get_uint32(context->settings, FreeRDP_DesktopHeight);
	bool scaled = freerdp_settings_get_bool(context->settings, FreeRDP_SmartSizing);

	if (h_context->window == NULL || !h_context->window->Lock())
		return gdi_resize(context->gdi, width, height);

	BOOL done = gdi_resize(context->gdi, width, height);
	if (done)
	{
		h_context->window->view->SetBufferSize(width, height);
		if (!scaled)
			h_context->window->ResizeTo(width - 1, height - 1);
		else if (!freerdp_settings_get_bool(context->settings, FreeRDP_Fullscreen))
			haiku_size_scaled_window(h_context->window, context->settings, width, height);
		h_context->window->view->Invalidate();
	}
	h_context->window->Unlock();
	return done;
}

// Where /f goes: /monitors:0 is the left (or top) monitor, /monitors:1 the next one; without it, the main screen.
// V\OS has a screen for each monitor. Haiku has one screen, which two monitors combined into one wide or tall desktop share.
static BRect haiku_fullscreen_frame(const rdpSettings* settings)
{
	BScreen screen;
	BRect frame = screen.Frame();
	if (freerdp_settings_get_uint32(settings, FreeRDP_NumMonitorIds) == 0)
		return frame;

	const UINT32* ids = (const UINT32*)freerdp_settings_get_pointer_array(settings, FreeRDP_MonitorIds, 0);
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
	if (!instance || !instance->context || !instance->context->settings)
		return FALSE;

	rdpSettings* settings = instance->context->settings;

	if (!freerdp_settings_set_bool(settings, FreeRDP_SoftwareGdi, TRUE))
		return FALSE;

	PubSub_SubscribeChannelConnected(instance->context->pubSub, haiku_OnChannelConnectedEventHandler);
	PubSub_SubscribeChannelDisconnected(instance->context->pubSub, haiku_OnChannelDisconnectedEventHandler);

	if (freerdp_settings_get_bool(settings, FreeRDP_Fullscreen))
	{
		BRect frame = haiku_fullscreen_frame(settings);
		if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, (UINT32)frame.Width() + 1)
			|| !freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, (UINT32)frame.Height() + 1))
			return FALSE;
	}

	return TRUE;
}

static BOOL haiku_post_connect(freerdp* instance)
{
	rdpContext* context = instance->context;
	HaikuContext* h_context = (HaikuContext*)context;

	if (!gdi_init(instance, PIXEL_FORMAT_BGRA32))
		return FALSE;

	rdpGdi* gdi = context->gdi;
	rdpSettings* settings = context->settings;

	context->update->BeginPaint = haiku_begin_paint;
	context->update->EndPaint = haiku_end_paint;
	context->update->DesktopResize = haiku_desktop_resize;

	if (h_context->window == NULL)
	{
		char wndTitle[256]={"FreeRDP"};
		bool fullscreen = freerdp_settings_get_bool(settings, FreeRDP_Fullscreen);
		const char* title = freerdp_settings_get_string(settings, FreeRDP_WindowTitle);
		const char* server = freerdp_settings_get_string(settings, FreeRDP_ServerHostname);
		UINT32 port = freerdp_settings_get_uint32(settings, FreeRDP_ServerPort);

		BRect rect = BRect(50, 50, 50 + gdi->width, 50 + gdi->height);

		if (fullscreen)
		{
			rect = haiku_fullscreen_frame(settings);
			rect.right = rect.left + gdi->width;
			rect.bottom = rect.top + gdi->height;
		}

		if (title != NULL)
			snprintf(wndTitle, sizeof(wndTitle), "%s", title);
		else if (port == 3389)
			snprintf(wndTitle, sizeof(wndTitle), "FreeRDP: %s", server);
		else
			snprintf(wndTitle, sizeof(wndTitle), "FreeRDP: %s:%u", server, (unsigned)port);

		h_context->window = new RDPWindow(rect, wndTitle, instance);
		// no border to reach over onto the other monitor
		if (fullscreen)
			h_context->window->SetLook(B_NO_BORDER_WINDOW_LOOK);
		if (freerdp_settings_get_bool(settings, FreeRDP_SmartSizing))
		{
			RDPView* view = h_context->window->view;
			view->SetFlags(view->Flags() | B_FULL_UPDATE_ON_RESIZE);
			view->SetViewColor(B_TRANSPARENT_COLOR);
			if (!fullscreen)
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

	while (!freerdp_shall_disconnect_context(context))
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
	instance->AuthenticateEx = client_cli_authenticate_ex;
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
	} else if (freerdp_settings_get_string(settings, FreeRDP_ServerHostname) != NULL && !haiku_ask_credentials(settings))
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
