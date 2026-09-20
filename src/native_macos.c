/* native_macos.c - macOS: the time since the last keyboard and pointer events in the login session, from CoreGraphics, which needs no
   Accessibility permission, and the session's screen lock, from its session dictionary. This is the only file that includes a
   CoreGraphics header, and it is built on macOS alone. */

#include "native.h"

#include "model.h"

#include "libdesktop/sys/time.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>

#include <math.h>
#include <stddef.h>
#include <string.h>

enum
{
	/* A second report of the same event within this much is jitter, not a new event. */
	EA_JITTER_NS = 50000000
};

static const CGEventType mouse_types[] = {
	kCGEventMouseMoved,        kCGEventLeftMouseDown,  kCGEventLeftMouseDragged, kCGEventRightMouseDown,
	kCGEventRightMouseDragged, kCGEventOtherMouseDown, kCGEventScrollWheel,
};

static const CGEventType key_types[] = {
	kCGEventKeyDown,
	kCGEventFlagsChanged,
};

/* The newest moment of each kind of input, as the last sample saw it. */
static struct
{
	ea_input_stamp mouse;
	ea_input_stamp keyboard;
} last_event;

/* The shortest idle time over the event types, in seconds; negative where none of them reports one. */
static double min_idle_seconds(const CGEventType* types, const size_t count)
{
	double best = -1.0;
	for (size_t i = 0; i < count; ++i)
	{
		const double seconds = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateCombinedSessionState,
		                                                              types[i]);
		if (!isfinite(seconds) || seconds < 0.0)
		{
			continue;
		}
		if (best < 0.0 || seconds < best)
		{
			best = seconds;
		}
	}
	return best;
}

uint64_t ea_native_elapsed_ms(void)
{
	return sys_monotonic_ns() / UINT64_C(1000000);
}

bool ea_native_input_open(void)
{
	memset(&last_event, 0, sizeof last_event);
	return true;
}

void ea_native_input_close(void)
{
	memset(&last_event, 0, sizeof last_event);
}

/* Each kind of input is one account, with its own newest moment: a kind the system does not report is unknown. */
ea_input_sample ea_native_input_sample(void)
{
	const double mouse_idle = min_idle_seconds(mouse_types, sizeof mouse_types / sizeof mouse_types[0]);
	const double key_idle = min_idle_seconds(key_types, sizeof key_types / sizeof key_types[0]);
	const int64_t now = (int64_t)sys_monotonic_ns();
	const ea_seen mouse = ea_input_observe(&last_event.mouse, mouse_idle >= 0.0, now - (int64_t)(mouse_idle * 1e9),
	                                       EA_JITTER_NS);
	const ea_seen keyboard = ea_input_observe(&last_event.keyboard, key_idle >= 0.0, now - (int64_t)(key_idle * 1e9),
	                                          EA_JITTER_NS);
	return ea_input_classify(mouse, keyboard);
}

bool ea_native_screen_locked(void)
{
	const CFDictionaryRef session = CGSessionCopyCurrentDictionary();
	if (session == NULL)
	{
		return false;
	}
	const void* value = CFDictionaryGetValue(session, CFSTR("CGSSessionScreenIsLocked"));
	const bool locked = value != NULL && CFGetTypeID(value) == CFBooleanGetTypeID() &&
	                    CFBooleanGetValue((CFBooleanRef)value);
	CFRelease(session);
	return locked;
}

bool ea_native_tray_supported(void)
{
	return false;
}
