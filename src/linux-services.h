// linux-services.h - The explicitly app-native Linux monitoring seam.
//
// Other programs' keyboard and mouse input is the display server's to report. In an X11 session the
// server's MIT-SCREEN-SAVER extension gives the time since the last input, and the pointer's place tells
// mouse from keyboard as it does on Windows; a running screen saver is a locked screen, which
// platform::is_screen_locked says. Wayland reports none of it to an application, so there - and wherever
// libX11 and libXss, loaded by name rather than linked, are missing - every sample says that activity is
// unknown.

#pragma once

#include "app-services.h"

#include <chrono>
#include <memory>
#include <optional>
#include <utility>

// The session's X server, opened where this is an X11 session whose server has the extension.
class x11_activity;
std::shared_ptr<x11_activity> open_x11_activity();

class linux_input_monitor final : public input_monitor
{
public:
	explicit linux_input_monitor(std::shared_ptr<x11_activity> x11);

	input_sample sample() override;

private:
	std::shared_ptr<x11_activity> _x11;
	// When the server last saw input, on this process's clock.
	std::optional<std::chrono::steady_clock::time_point> _last_input;
	core::pointi _last_pointer;
};
