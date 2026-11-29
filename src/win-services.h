// win-services.h - The explicitly app-native Windows monitoring seam.
//
// GetLastInputInfo is a domain input that does not belong in libdesktop's
// generic GUI or persistence services.  Tray, settings, files and the session's
// lock are deliberately absent: desktop-services.h routes those through
// libdesktop.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WINVER
#define WINVER _WIN32_WINNT_WIN10
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT _WIN32_WINNT_WIN10
#endif

#include "app-services.h"

#include <windows.h>

class win_input_monitor final : public input_monitor
{
public:
	win_input_monitor() { seed(); }

	input_sample sample() override
	{
		LASTINPUTINFO last_input{sizeof(LASTINPUTINFO)};
		if (!GetLastInputInfo(&last_input) || last_input.dwTime == _last_input_tick) return {};

		// Keep the old sampling contract: a changed last-input tick is counted
		// once, and a failed cursor query is not misclassified as keyboard input.
		_last_input_tick = last_input.dwTime;

		POINT cursor = {};
		if (!GetCursorPos(&cursor)) return {};

		if (cursor.x != _last_mouse.x || cursor.y != _last_mouse.y)
		{
			_last_mouse = cursor;
			return {.mouse = 1};
		}

		return {.keyboard = 1};
	}

private:
	void seed()
	{
		LASTINPUTINFO last_input{sizeof(LASTINPUTINFO)};
		if (GetLastInputInfo(&last_input)) _last_input_tick = last_input.dwTime;
		GetCursorPos(&_last_mouse);
	}

	DWORD _last_input_tick = 0;
	POINT _last_mouse = {};
};
