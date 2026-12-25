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

static struct
{
	bool has_mouse;
	int64_t mouse_ns;
	bool has_keyboard;
	int64_t keyboard_ns;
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

/* What one sample saw of a kind of input. */
typedef enum
{
	/* The system did not say, or there was no earlier event to compare with. */
	EA_OBSERVED_UNKNOWN,
	EA_OBSERVED_NONE,
	EA_OBSERVED_NEW
} ea_observed;

/* Whether an event newer than the last one seen happened, given how long ago the system says the last one was. */
static ea_observed observed_new_event(const double idle_seconds, const int64_t now_ns, bool* has_last, int64_t* last_ns)
{
	if (idle_seconds < 0.0)
	{
		return EA_OBSERVED_UNKNOWN;
	}
	const int64_t event_ns = now_ns - (int64_t)(idle_seconds * 1e9);
	if (!*has_last)
	{
		*has_last = true;
		*last_ns = event_ns;
		return EA_OBSERVED_UNKNOWN;
	}
	if (event_ns > *last_ns + EA_JITTER_NS)
	{
		*last_ns = event_ns;
		return EA_OBSERVED_NEW;
	}
	return EA_OBSERVED_NONE;
}

uint64_t ea_native_elapsed_ms(void)
{
	return sys_monotonic_ns() / UINT64_C(1000000);
}

bool ea_native_input_open(void)
{
	last_event.has_mouse = false;
	last_event.has_keyboard = false;
	return true;
}

void ea_native_input_close(void)
{
	last_event.has_mouse = false;
	last_event.has_keyboard = false;
}

ea_input_sample ea_native_input_sample(void)
{
	const double mouse_idle = min_idle_seconds(mouse_types, sizeof mouse_types / sizeof mouse_types[0]);
	const double key_idle = min_idle_seconds(key_types, sizeof key_types / sizeof key_types[0]);
	ea_input_sample sample = {0, 0, false};
	const int64_t now = (int64_t)sys_monotonic_ns();
	const ea_observed mouse = observed_new_event(mouse_idle, now, &last_event.has_mouse, &last_event.mouse_ns);
	const ea_observed keyboard = observed_new_event(key_idle, now, &last_event.has_keyboard, &last_event.keyboard_ns);
	/* A kind of input the system did not report, or the first sample of it, is unknown rather than idle. */
	if (mouse == EA_OBSERVED_UNKNOWN || keyboard == EA_OBSERVED_UNKNOWN)
	{
		return sample;
	}
	sample.known = true;
	sample.mouse = mouse == EA_OBSERVED_NEW ? 1 : 0;
	sample.keyboard = keyboard == EA_OBSERVED_NEW ? 1 : 0;
	return sample;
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
