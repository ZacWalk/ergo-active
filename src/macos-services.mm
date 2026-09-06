// macos-services.mm - CoreGraphics keyboard and mouse activity sampling for macOS.

#include "macos-services.h"

#import <CoreGraphics/CoreGraphics.h>

#include <algorithm>
#include <cmath>

namespace
{
	constexpr auto jitter_margin = std::chrono::milliseconds(50);

	double min_idle_seconds(const CGEventType* types, const size_t count)
	{
		double best = -1.0;
		for (size_t i = 0; i < count; ++i)
		{
			const double s = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateCombinedSessionState, types[i]);
			if (!std::isfinite(s) || s < 0.0) continue;
			if (best < 0.0 || s < best) best = s;
		}
		return best;
	}

	bool observed_new_event(const double idle_seconds, const std::chrono::steady_clock::time_point now,
	                        std::optional<std::chrono::steady_clock::time_point>& last)
	{
		if (idle_seconds < 0.0) return false;
		const auto idle = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
			std::chrono::duration<double>(idle_seconds));
		const auto event_time = now - idle;
		if (!last.has_value())
		{
			last = event_time;
			return false;
		}
		if (event_time > *last + jitter_margin)
		{
			last = event_time;
			return true;
		}
		return false;
	}
}

input_sample macos_input_monitor::sample()
{
	static constexpr CGEventType mouse_types[] = {
		kCGEventMouseMoved,   kCGEventLeftMouseDown,  kCGEventLeftMouseDragged,
		kCGEventRightMouseDown, kCGEventRightMouseDragged, kCGEventOtherMouseDown,
		kCGEventScrollWheel,
	};
	static constexpr CGEventType key_types[] = {
		kCGEventKeyDown,
		kCGEventFlagsChanged,
	};

	const double mouse_idle = min_idle_seconds(mouse_types, std::size(mouse_types));
	const double key_idle = min_idle_seconds(key_types, std::size(key_types));
	if (mouse_idle < 0.0 && key_idle < 0.0) return {.known = false};

	const auto now = std::chrono::steady_clock::now();
	input_sample out;
	out.known = true;
	if (observed_new_event(mouse_idle, now, _last_mouse)) out.mouse = 1;
	if (observed_new_event(key_idle, now, _last_keyboard)) out.keyboard = 1;
	return out;
}
