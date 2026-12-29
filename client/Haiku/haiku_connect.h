// The window that asks where to connect, shown when the program is started without options. Each connection runs as a
// second copy of this program, so the window stays when a session ends or fails.
#pragma once

// what a session started by the window reports when it ends
enum {
	HAIKU_SESSION_OK = 0,
	HAIKU_SESSION_SIGN_IN_FAILED = 2,
	HAIKU_SESSION_NO_CONNECTION = 3
};

// set in a session's environment: its password comes on standard input, and questions are asked in a window
#define HAIKU_SESSION_VARIABLE "FREERDP_GFX_SESSION"

int haiku_connect_window(const char* program);
