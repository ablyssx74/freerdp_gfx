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

#include "haiku_freerdp.h"
#include "haiku_clipboard.h"

#include <Clipboard.h>

UINT haiku_cliprdr_send_client_format_list(CliprdrClientContext* cliprdr)
{
	UINT rc = ERROR_INTERNAL_ERROR;
	UINT32 index;
	UINT32 formatId;
	UINT32 numFormats;
	UINT32* pFormatIds;
	const char* formatName;
	CLIPRDR_FORMAT* formats;
	CLIPRDR_FORMAT_LIST formatList;

	if (!cliprdr)
		return ERROR_INVALID_PARAMETER;

	HaikuContext* hfc = (HaikuContext*)cliprdr->custom;

	if (!hfc || !hfc->cliprdr)
		return ERROR_INVALID_PARAMETER;

	ZeroMemory(&formatList, sizeof(CLIPRDR_FORMAT_LIST));
	pFormatIds = NULL;
	numFormats = ClipboardGetFormatIds(hfc->clipboard, &pFormatIds);
	formats = (CLIPRDR_FORMAT*)calloc(numFormats, sizeof(CLIPRDR_FORMAT));

	if (!formats)
		goto fail;

	for (index = 0; index < numFormats; index++)
	{
		formatId = pFormatIds[index];
		formatName = ClipboardGetFormatName(hfc->clipboard, formatId);
		formats[index].formatId = formatId;
		formats[index].formatName = NULL;

		if ((formatId > CF_MAX) && formatName)
		{
			formats[index].formatName = _strdup(formatName);

			if (!formats[index].formatName)
				goto fail;
		}
	}

	formatList.msgFlags = CB_RESPONSE_OK;
	formatList.numFormats = numFormats;
	formatList.formats = formats;
	formatList.msgType = CB_FORMAT_LIST;

	if (!hfc->cliprdr->ClientFormatList)
		goto fail;

	rc = hfc->cliprdr->ClientFormatList(hfc->cliprdr, &formatList);

fail:
	free(pFormatIds);
	free(formats);

	return rc;
}

static UINT haiku_cliprdr_send_client_format_data_request(CliprdrClientContext* cliprdr,
                                                            UINT32 formatId)
{
	UINT rc = ERROR_INVALID_PARAMETER;
	CLIPRDR_FORMAT_DATA_REQUEST formatDataRequest;
	HaikuContext* hfc;

	if (!cliprdr)
		goto fail;

	hfc = (HaikuContext*)cliprdr->custom;

	if (!hfc || !hfc->clipboardRequestEvent || !cliprdr->ClientFormatDataRequest)
		goto fail;

	ZeroMemory(&formatDataRequest, sizeof(CLIPRDR_FORMAT_DATA_REQUEST));
	formatDataRequest.msgType = CB_FORMAT_DATA_REQUEST;
	formatDataRequest.msgFlags = 0;
	formatDataRequest.requestedFormatId = formatId;
	hfc->requestedFormatId = formatId;
	ResetEvent(hfc->clipboardRequestEvent);
	rc = cliprdr->ClientFormatDataRequest(cliprdr, &formatDataRequest);

fail:
	return rc;
}

static UINT haiku_cliprdr_send_client_capabilities(CliprdrClientContext* cliprdr)
{
	CLIPRDR_CAPABILITIES capabilities;
	CLIPRDR_GENERAL_CAPABILITY_SET generalCapabilitySet;

	if (!cliprdr || !cliprdr->ClientCapabilities)
		return ERROR_INVALID_PARAMETER;

	capabilities.cCapabilitiesSets = 1;
	capabilities.capabilitySets = (CLIPRDR_CAPABILITY_SET*)&(generalCapabilitySet);
	generalCapabilitySet.capabilitySetType = CB_CAPSTYPE_GENERAL;
	generalCapabilitySet.capabilitySetLength = 12;
	generalCapabilitySet.version = CB_CAPS_VERSION_2;
	generalCapabilitySet.generalFlags = CB_USE_LONG_FORMAT_NAMES;

	return cliprdr->ClientCapabilities(cliprdr, &capabilities);
}

static UINT haiku_cliprdr_monitor_ready(CliprdrClientContext* cliprdr,
                                          const CLIPRDR_MONITOR_READY* monitorReady)
{
	UINT rc;

	HaikuContext* hfc;

	if (!cliprdr || !monitorReady)
		return ERROR_INVALID_PARAMETER;

	hfc = (HaikuContext*)cliprdr->custom;

	if (!hfc)
		return ERROR_INVALID_PARAMETER;

	if ((rc = haiku_cliprdr_send_client_capabilities(cliprdr)) != CHANNEL_RC_OK)
		return rc;

	if ((rc = haiku_cliprdr_send_client_format_list(cliprdr)) != CHANNEL_RC_OK)
		return rc;

	hfc->clipboardSync = TRUE;

	return CHANNEL_RC_OK;
}

static UINT haiku_cliprdr_server_capabilities(CliprdrClientContext* cliprdr,
                                                const CLIPRDR_CAPABILITIES* capabilities)
{
	UINT32 index;
	CLIPRDR_CAPABILITY_SET* capabilitySet;

	HaikuContext* hfc;

	if (!cliprdr || !capabilities)
		return ERROR_INVALID_PARAMETER;

	hfc = (HaikuContext*)cliprdr->custom;

	if (!hfc)
		return ERROR_INVALID_PARAMETER;

	for (index = 0; index < capabilities->cCapabilitiesSets; index++)
	{
		capabilitySet = &(capabilities->capabilitySets[index]);

		if ((capabilitySet->capabilitySetType == CB_CAPSTYPE_GENERAL) &&
		    (capabilitySet->capabilitySetLength >= CB_CAPSTYPE_GENERAL_LEN))
		{
			CLIPRDR_GENERAL_CAPABILITY_SET* generalCapabilitySet =
			    (CLIPRDR_GENERAL_CAPABILITY_SET*)capabilitySet;
			hfc->clipboardCapabilities = generalCapabilitySet->generalFlags;
			break;
		}
	}

	return CHANNEL_RC_OK;
}

static UINT haiku_cliprdr_server_format_list(CliprdrClientContext* cliprdr,
                                               const CLIPRDR_FORMAT_LIST* formatList)
{
	UINT rc;
	UINT32 index;
	CLIPRDR_FORMAT* format;
	HaikuContext* hfc;

	if (!cliprdr || !formatList)
		return ERROR_INVALID_PARAMETER;

	hfc = (HaikuContext*)cliprdr->custom;

	if (!hfc)
		return ERROR_INVALID_PARAMETER;

	if (hfc->serverFormats)
	{
		for (index = 0; index < hfc->numServerFormats; index++)
			free(hfc->serverFormats[index].formatName);

		free(hfc->serverFormats);
		hfc->serverFormats = NULL;
		hfc->numServerFormats = 0;
	}

	if (formatList->numFormats < 1)
		return CHANNEL_RC_OK;

	hfc->numServerFormats = formatList->numFormats;
	hfc->serverFormats = (CLIPRDR_FORMAT*)calloc(hfc->numServerFormats, sizeof(CLIPRDR_FORMAT));

	if (!hfc->serverFormats)
		return CHANNEL_RC_NO_MEMORY;

	for (index = 0; index < hfc->numServerFormats; index++)
	{
		hfc->serverFormats[index].formatId = formatList->formats[index].formatId;
		hfc->serverFormats[index].formatName = NULL;

		if (formatList->formats[index].formatName)
		{
			hfc->serverFormats[index].formatName = _strdup(formatList->formats[index].formatName);

			if (!hfc->serverFormats[index].formatName)
				return CHANNEL_RC_NO_MEMORY;
		}
	}

	for (index = 0; index < hfc->numServerFormats; index++)
	{
		format = &(hfc->serverFormats[index]);

		if (format->formatId == CF_UNICODETEXT)
		{
			if ((rc = haiku_cliprdr_send_client_format_data_request(cliprdr, CF_UNICODETEXT)) != CHANNEL_RC_OK)
				return rc;
			break;
		}
		else if (format->formatId == CF_TEXT)
		{
			if ((rc = haiku_cliprdr_send_client_format_data_request(cliprdr, CF_TEXT)) != CHANNEL_RC_OK)
				return rc;
			break;
		}
	}

	return CHANNEL_RC_OK;
}

static UINT
haiku_cliprdr_server_format_list_response(CliprdrClientContext* cliprdr,
                                            const CLIPRDR_FORMAT_LIST_RESPONSE* formatListResponse)
{
	return CHANNEL_RC_OK;
}

static UINT
haiku_cliprdr_server_lock_clipboard_data(CliprdrClientContext* cliprdr,
                                           const CLIPRDR_LOCK_CLIPBOARD_DATA* lockClipboardData)
{
	return CHANNEL_RC_OK;
}

static UINT haiku_cliprdr_server_unlock_clipboard_data(
    CliprdrClientContext* cliprdr, const CLIPRDR_UNLOCK_CLIPBOARD_DATA* unlockClipboardData)
{
	return CHANNEL_RC_OK;
}

static UINT
haiku_cliprdr_server_format_data_request(CliprdrClientContext* cliprdr,
                                           const CLIPRDR_FORMAT_DATA_REQUEST* formatDataRequest)
{
	UINT rc;
	BYTE* data;
	UINT32 size;
	UINT32 formatId;
	CLIPRDR_FORMAT_DATA_RESPONSE response;
	HaikuContext* hfc;

	if (!cliprdr || !formatDataRequest || !cliprdr->ClientFormatDataResponse)
		return ERROR_INVALID_PARAMETER;

	hfc = (HaikuContext*)cliprdr->custom;

	if (!hfc)
		return ERROR_INVALID_PARAMETER;

	ZeroMemory(&response, sizeof(CLIPRDR_FORMAT_DATA_RESPONSE));
	formatId = formatDataRequest->requestedFormatId;
	data = (BYTE*)ClipboardGetData(hfc->clipboard, formatId, &size);
	response.msgFlags = CB_RESPONSE_OK;
	response.dataLen = size;
	response.requestedFormatData = data;

	if (!data)
	{
		response.msgFlags = CB_RESPONSE_FAIL;
		response.dataLen = 0;
		response.requestedFormatData = NULL;
	}

	rc = cliprdr->ClientFormatDataResponse(cliprdr, &response);
	free(data);
	return rc;
}

static UINT
haiku_cliprdr_server_format_data_response(CliprdrClientContext* cliprdr,
                                            const CLIPRDR_FORMAT_DATA_RESPONSE* formatDataResponse)
{
	char* data;
	UINT32 size;
	UINT32 index;
	UINT32 formatId;
	CLIPRDR_FORMAT* format = NULL;
	HaikuContext* hfc;
	freerdp* instance;

	if (!cliprdr || !formatDataResponse)
		return ERROR_INVALID_PARAMETER;

	hfc = (HaikuContext*)cliprdr->custom;

	if (!hfc)
		return ERROR_INVALID_PARAMETER;

	instance = ((rdpContext*)hfc)->instance;

	if (!instance)
		return ERROR_INVALID_PARAMETER;

	for (index = 0; index < hfc->numServerFormats; index++)
	{
		if (hfc->requestedFormatId == hfc->serverFormats[index].formatId)
			format = &(hfc->serverFormats[index]);
	}

	if (!format)
	{
		SetEvent(hfc->clipboardRequestEvent);
		return ERROR_INTERNAL_ERROR;
	}

	if (format->formatName)
		formatId = ClipboardRegisterFormat(hfc->clipboard, format->formatName);
	else
		formatId = format->formatId;

	size = formatDataResponse->dataLen;

	if (!ClipboardSetData(hfc->clipboard, formatId, formatDataResponse->requestedFormatData, size))
		return ERROR_INTERNAL_ERROR;

	SetEvent(hfc->clipboardRequestEvent);

	if ((formatId == CF_TEXT) || (formatId == CF_UNICODETEXT))
	{
		formatId = ClipboardRegisterFormat(hfc->clipboard, "UTF8_STRING");
		data = (char*)ClipboardGetData(hfc->clipboard, formatId, &size);

		BMessage *clip = NULL;
		if(be_clipboard->Lock() && size != 0)
		{
			be_clipboard->Clear();
			if((clip = be_clipboard->Data()))
			{
				clip->AddData("text/plain", B_MIME_TYPE, data, size + 1);
				be_clipboard->Commit();
			}
			be_clipboard->Unlock();
		}
	}

	return CHANNEL_RC_OK;
}

static UINT haiku_cliprdr_server_file_contents_request(
    CliprdrClientContext* cliprdr, const CLIPRDR_FILE_CONTENTS_REQUEST* fileContentsRequest)
{
	return CHANNEL_RC_OK;
}

static UINT haiku_cliprdr_server_file_contents_response(
    CliprdrClientContext* cliprdr, const CLIPRDR_FILE_CONTENTS_RESPONSE* fileContentsResponse)
{
	return CHANNEL_RC_OK;
}

BOOL haiku_cliprdr_init(HaikuContext* hfc, CliprdrClientContext* cliprdr)
{
	cliprdr->custom = (void *)hfc;
	hfc->cliprdr = cliprdr;

	hfc->clipboard = ClipboardCreate();
	hfc->clipboardRequestEvent = CreateEvent(NULL, TRUE, FALSE, NULL);

	cliprdr->MonitorReady = haiku_cliprdr_monitor_ready;
	cliprdr->ServerCapabilities = haiku_cliprdr_server_capabilities;
	cliprdr->ServerFormatList = haiku_cliprdr_server_format_list;
	cliprdr->ServerFormatListResponse = haiku_cliprdr_server_format_list_response;
	cliprdr->ServerLockClipboardData = haiku_cliprdr_server_lock_clipboard_data;
	cliprdr->ServerUnlockClipboardData = haiku_cliprdr_server_unlock_clipboard_data;
	cliprdr->ServerFormatDataRequest = haiku_cliprdr_server_format_data_request;
	cliprdr->ServerFormatDataResponse = haiku_cliprdr_server_format_data_response;
	cliprdr->ServerFileContentsRequest = haiku_cliprdr_server_file_contents_request;
	cliprdr->ServerFileContentsResponse = haiku_cliprdr_server_file_contents_response;

	return TRUE;
}

BOOL haiku_cliprdr_uninit(HaikuContext* hfc, CliprdrClientContext* cliprdr)
{
	cliprdr->custom = NULL;
	hfc->cliprdr = NULL;

	ClipboardDestroy(hfc->clipboard);
	CloseHandle(hfc->clipboardRequestEvent);

	return TRUE;
}
