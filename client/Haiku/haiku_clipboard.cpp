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

#include "haiku_freerdp.h"
#include "haiku_clipboard.h"

#include <Clipboard.h>
#include <String.h>

// Plain text only, in both directions.

// The host clipboard's text. The caller holds the clipboard's lock.
static bool haiku_clipboard_text(BString& text)
{
	BMessage* clip = be_clipboard->Data();
	const void* data = NULL;
	ssize_t size = 0;

	if (clip == NULL || clip->FindData("text/plain", B_MIME_TYPE, &data, &size) != B_OK || size <= 0)
		return false;
	text.SetTo((const char*)data, size);
	return text.Length() > 0;
}

static UINT haiku_cliprdr_send_format_list(CliprdrClientContext* cliprdr, bool hasText)
{
	CLIPRDR_FORMAT format = {};
	CLIPRDR_FORMAT_LIST list = {};

	format.formatId = CF_UNICODETEXT;
	list.common.msgType = CB_FORMAT_LIST;
	list.numFormats = hasText ? 1 : 0;
	list.formats = &format;
	return cliprdr->ClientFormatList(cliprdr, &list);
}

void haiku_cliprdr_changed(HaikuContext* hfc)
{
	CliprdrClientContext* cliprdr = hfc->cliprdr;
	BString text;

	if (cliprdr == NULL || !be_clipboard->Lock())
		return;
	bool hasText = haiku_clipboard_text(text);
	bool fromServer = hasText && hfc->clipboardFromServer != NULL && text == hfc->clipboardFromServer;
	be_clipboard->Unlock();

	if (!fromServer)
		haiku_cliprdr_send_format_list(cliprdr, hasText);
}

static UINT haiku_cliprdr_monitor_ready(CliprdrClientContext* cliprdr, const CLIPRDR_MONITOR_READY* monitorReady)
{
	CLIPRDR_CAPABILITIES capabilities = {};
	CLIPRDR_GENERAL_CAPABILITY_SET general = {};

	general.capabilitySetType = CB_CAPSTYPE_GENERAL;
	general.capabilitySetLength = CB_CAPSTYPE_GENERAL_LEN;
	general.version = CB_CAPS_VERSION_2;
	general.generalFlags = CB_USE_LONG_FORMAT_NAMES;
	capabilities.cCapabilitiesSets = 1;
	capabilities.capabilitySets = (CLIPRDR_CAPABILITY_SET*)&general;

	UINT rc = cliprdr->ClientCapabilities(cliprdr, &capabilities);
	if (rc != CHANNEL_RC_OK)
		return rc;

	BString text;
	bool hasText = false;
	if (be_clipboard->Lock()) {
		hasText = haiku_clipboard_text(text);
		be_clipboard->Unlock();
	}
	return haiku_cliprdr_send_format_list(cliprdr, hasText);
}

static UINT haiku_cliprdr_server_format_list(CliprdrClientContext* cliprdr, const CLIPRDR_FORMAT_LIST* formatList)
{
	HaikuContext* hfc = (HaikuContext*)cliprdr->custom;
	CLIPRDR_FORMAT_LIST_RESPONSE response = {};

	response.common.msgType = CB_FORMAT_LIST_RESPONSE;
	response.common.msgFlags = CB_RESPONSE_OK;
	UINT rc = cliprdr->ClientFormatListResponse(cliprdr, &response);
	if (rc != CHANNEL_RC_OK)
		return rc;

	if (be_clipboard->Lock()) {
		free(hfc->clipboardFromServer);
		hfc->clipboardFromServer = NULL;
		be_clipboard->Unlock();
	}

	UINT32 wanted = 0;
	for (UINT32 i = 0; i < formatList->numFormats; i++) {
		UINT32 id = formatList->formats[i].formatId;
		if (id == CF_UNICODETEXT || (id == CF_TEXT && wanted == 0))
			wanted = id;
	}
	if (wanted == 0)
		return CHANNEL_RC_OK;

	CLIPRDR_FORMAT_DATA_REQUEST request = {};
	request.common.msgType = CB_FORMAT_DATA_REQUEST;
	request.requestedFormatId = wanted;
	hfc->requestedFormatId = wanted;
	return cliprdr->ClientFormatDataRequest(cliprdr, &request);
}

static UINT haiku_cliprdr_server_format_data_request(CliprdrClientContext* cliprdr,
	const CLIPRDR_FORMAT_DATA_REQUEST* request)
{
	CLIPRDR_FORMAT_DATA_RESPONSE response = {};
	BString text;
	WCHAR* wide = NULL;

	if (be_clipboard->Lock()) {
		haiku_clipboard_text(text);
		be_clipboard->Unlock();
	}
	// Windows ends lines with a return and a line feed
	text.ReplaceAll("\r\n", "\n");
	text.ReplaceAll("\n", "\r\n");

	response.common.msgType = CB_FORMAT_DATA_RESPONSE;
	response.common.msgFlags = CB_RESPONSE_FAIL;
	if (request->requestedFormatId == CF_UNICODETEXT) {
		size_t length = 0;
		wide = ConvertUtf8ToWCharAlloc(text.String(), &length);
		if (wide != NULL) {
			response.common.msgFlags = CB_RESPONSE_OK;
			response.common.dataLen = (length + 1) * sizeof(WCHAR);
			response.requestedFormatData = (const BYTE*)wide;
		}
	} else if (request->requestedFormatId == CF_TEXT) {
		response.common.msgFlags = CB_RESPONSE_OK;
		response.common.dataLen = text.Length() + 1;
		response.requestedFormatData = (const BYTE*)text.String();
	}

	UINT rc = cliprdr->ClientFormatDataResponse(cliprdr, &response);
	free(wide);
	return rc;
}

static UINT haiku_cliprdr_server_format_data_response(CliprdrClientContext* cliprdr,
	const CLIPRDR_FORMAT_DATA_RESPONSE* response)
{
	HaikuContext* hfc = (HaikuContext*)cliprdr->custom;
	const char* data = (const char*)response->requestedFormatData;
	UINT32 size = response->common.dataLen;
	BString text;

	if (!(response->common.msgFlags & CB_RESPONSE_OK) || data == NULL || size == 0)
		return CHANNEL_RC_OK;

	if (hfc->requestedFormatId == CF_UNICODETEXT) {
		char* utf8 = ConvertWCharNToUtf8Alloc((const WCHAR*)data, size / sizeof(WCHAR), NULL);
		if (utf8 == NULL)
			return CHANNEL_RC_OK;
		text = utf8;
		free(utf8);
	} else
		text.SetTo(data, strnlen(data, size));
	text.ReplaceAll("\r\n", "\n");

	if (text.Length() == 0 || !be_clipboard->Lock())
		return CHANNEL_RC_OK;

	free(hfc->clipboardFromServer);
	hfc->clipboardFromServer = _strdup(text.String());
	be_clipboard->Clear();
	BMessage* clip = be_clipboard->Data();
	if (clip != NULL) {
		clip->AddData("text/plain", B_MIME_TYPE, text.String(), text.Length());
		be_clipboard->Commit();
	}
	be_clipboard->Unlock();
	return CHANNEL_RC_OK;
}

void haiku_cliprdr_init(HaikuContext* hfc, CliprdrClientContext* cliprdr)
{
	cliprdr->custom = (void*)hfc;
	cliprdr->MonitorReady = haiku_cliprdr_monitor_ready;
	cliprdr->ServerFormatList = haiku_cliprdr_server_format_list;
	cliprdr->ServerFormatDataRequest = haiku_cliprdr_server_format_data_request;
	cliprdr->ServerFormatDataResponse = haiku_cliprdr_server_format_data_response;
	hfc->cliprdr = cliprdr;
}

void haiku_cliprdr_uninit(HaikuContext* hfc, CliprdrClientContext* cliprdr)
{
	hfc->cliprdr = NULL;
	cliprdr->custom = NULL;
	free(hfc->clipboardFromServer);
	hfc->clipboardFromServer = NULL;
}
