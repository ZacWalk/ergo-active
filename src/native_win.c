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
#include <string.h>

/* The Windows input monitor: the last tick read and its total, unwrapped so that a newer tick is a larger one, and the
   shared model's state for the account of input and the pointer. */
static struct
{
	ea_input_track track;
	DWORD last_tick;
	int64_t total_ticks;
	bool has_tick;
} monitor;

uint64_t ea_native_elapsed_ms(void)
{
	return GetTickCount64();
}

/* The newest input tick, unwrapped and kept for the next read. Only a tick that was read is kept. */
static int64_t advance_tick(const DWORD tick)
{
	monitor.total_ticks = monitor.has_tick ? ea_tick_unwrap(monitor.total_ticks, monitor.last_tick, tick)
	                                       : (int64_t)tick;
	monitor.last_tick = tick;
	monitor.has_tick = true;
	return monitor.total_ticks;
}

/* Reads the system's account of input and the cursor, once for a sample. */
static ea_input_reading read_system(void)
{
	LASTINPUTINFO last_input;
	ea_input_reading read;
	POINT cursor = {0, 0};
	memset(&read, 0, sizeof read);
	last_input.cbSize = sizeof last_input;
	read.reported = GetLastInputInfo(&last_input) != FALSE;
	if (read.reported)
	{
		read.newest_ns = advance_tick(last_input.dwTime);
	}
	read.pointer_read = GetCursorPos(&cursor) != FALSE;
	read.x = cursor.x;
	read.y = cursor.y;
	return read;
}

bool ea_native_input_open(void)
{
	/* The baseline is the system's now, so the first sample compares with it. */
	const ea_input_reading read = read_system();
	(void)ea_input_track_step(&monitor.track, &read, 0);
	return read.reported && read.pointer_read;
}

void ea_native_input_close(void)
{
	memset(&monitor, 0, sizeof monitor);
}

/* A tick that is read is consumed once, even where it cannot be classified; a failed read leaves the baseline for the next
   sample, and drops the pointer's place, so movement across the gap is not counted. */
ea_input_sample ea_native_input_sample(void)
{
	const ea_input_reading read = read_system();
	return ea_input_track_step(&monitor.track, &read, 0);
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
