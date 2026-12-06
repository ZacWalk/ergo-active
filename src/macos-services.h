// macos-services.h - The explicitly app-native macOS monitoring seam.
//
// CoreGraphics reports idle time separately for keyboard and pointer events across the active
// login session without requiring Accessibility permission.

#pragma once

#include "app-services.h"

#include <chrono>
#include <optional>

class macos_input_monitor final
{
public:
	macos_input_monitor() = default;

	input_sample sample();

private:
	std::optional<std::chrono::steady_clock::time_point> _last_mouse;
	std::optional<std::chrono::steady_clock::time_point> _last_keyboard;
};
