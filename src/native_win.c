/* native_win.c - Windows: the input other programs give, from GetLastInputInfo and the cursor, and the session's lock, from the
   terminal services session and the input desktop. This is the only file that includes a Windows header. */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "native.h"

#include "model.h"

#include <windows.h>
#include <wtsapi32.h>
#include <wchar.h>

static struct
{
	DWORD last_input_tick;
	POINT last_mouse;
	bool has_input_tick;
	bool has_mouse;
} monitor;

uint64_t ea_native_elapsed_ms(void)
{
	return GetTickCount64();
}

bool ea_native_input_open(void)
{
	LASTINPUTINFO last_input;
	last_input.cbSize = sizeof last_input;
	monitor.has_input_tick = GetLastInputInfo(&last_input) != FALSE;
	if (monitor.has_input_tick)
	{
		monitor.last_input_tick = last_input.dwTime;
	}
	monitor.has_mouse = monitor.has_input_tick && GetCursorPos(&monitor.last_mouse) != FALSE;
	return monitor.has_mouse;
}

void ea_native_input_close(void)
{
	monitor.has_input_tick = false;
	monitor.has_mouse = false;
}

/* Retire each observed tick even if it cannot be classified. After a failed read, rebase the cursor without counting
   movement across the gap. */
ea_input_sample ea_native_input_sample(void)
{
	LASTINPUTINFO last_input;
	last_input.cbSize = sizeof last_input;
	if (!GetLastInputInfo(&last_input))
	{
		monitor.has_mouse = false;
		return (ea_input_sample){0};
	}

	const bool had_input_tick = monitor.has_input_tick;
	const bool changed = had_input_tick && last_input.dwTime != monitor.last_input_tick;
	monitor.has_input_tick = true;
	monitor.last_input_tick = last_input.dwTime;
	ea_input_sample sample = {.known = had_input_tick && !changed};
	if (sample.known && monitor.has_mouse)
	{
		return sample;
	}

	POINT cursor = {0, 0};
	if (!GetCursorPos(&cursor))
	{
		monitor.has_mouse = false;
		return sample;
	}

	if (changed && monitor.has_mouse)
	{
		const bool moved = cursor.x != monitor.last_mouse.x || cursor.y != monitor.last_mouse.y;
		const ea_input_counts counts = ea_classify_input(true, moved, true, false);
		sample = (ea_input_sample){.mouse = counts.mouse, .keyboard = counts.keyboard, .known = true};
	}
	monitor.last_mouse = cursor;
	monitor.has_mouse = true;
	return sample;
}

/* The session's state says a lock; the input desktop says a lock the state has not caught up with yet, or a secure prompt over
   the desktop: one this session cannot open, or one other than its own. */
bool ea_native_screen_locked(void)
{
	LPWSTR buffer = NULL;
	DWORD bytes = 0;
	if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx, &buffer,
	                                &bytes) &&
	    buffer != NULL)
	{
		const WTSINFOEXW* info = (const WTSINFOEXW*)buffer;
		const bool locked = info->Level == 1 && info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK;
		WTSFreeMemory(buffer);
		if (locked)
		{
			return true;
		}
	}

	const HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
	if (desktop == NULL)
	{
		return true;
	}
	wchar_t name[32] = {0};
	DWORD needed = 0;
	const BOOL named = GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof name, &needed) != FALSE;
	CloseDesktop(desktop);
	return named && _wcsicmp(name, L"Default") != 0;
}

bool ea_native_tray_supported(void)
{
	return true;
}
