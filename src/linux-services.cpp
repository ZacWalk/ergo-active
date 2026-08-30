// linux-services.cpp - The X server's account of the session's activity, through libX11 and libXss
// loaded by name: without their headers at build time, or the libraries at run time, there is none.

#include "linux-services.h"

#include "dashboard-policy.h"

#include <cstdint>
#include <optional>

#if __has_include(<X11/Xlib.h>) && __has_include(<X11/extensions/scrnsaver.h>)
#include <cstdlib>
#include <dlfcn.h>
#include <string_view>
#include <X11/Xlib.h>
#include <X11/extensions/scrnsaver.h>
#define ERGO_ACTIVE_X11 1
#endif

class x11_activity
{
public:
	struct state
	{
		uint64_t idle_ms = 0;
		bool screen_saver_on = false;
	};

#ifdef ERGO_ACTIVE_X11
	x11_activity() = default;
	x11_activity(const x11_activity&) = delete;
	x11_activity& operator=(const x11_activity&) = delete;

	~x11_activity()
	{
		if (_display) _close_display(_display);
		if (_xss) dlclose(_xss);
		if (_x11) dlclose(_x11);
	}

	bool open()
	{
		_x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
		_xss = dlopen("libXss.so.1", RTLD_NOW | RTLD_LOCAL);
		if (!_x11 || !_xss) return false;
		if (!bind(_x11, "XOpenDisplay", _open_display) || !bind(_x11, "XCloseDisplay", _close_display) ||
		    !bind(_x11, "XDefaultRootWindow", _default_root) || !bind(_x11, "XQueryPointer", _query_pointer) ||
		    !bind(_xss, "XScreenSaverQueryExtension", _query_extension) ||
		    !bind(_xss, "XScreenSaverQueryInfo", _query_info))
			return false;

		_display = _open_display(nullptr);
		if (!_display) return false;
		int event_base = 0;
		int error_base = 0;
		if (!_query_extension(_display, &event_base, &error_base)) return false;
		_root = _default_root(_display);
		return true;
	}

	std::optional<state> query()
	{
		XScreenSaverInfo info{};
		if (!_query_info(_display, _root, &info)) return std::nullopt;
		return state{info.idle, info.state == ScreenSaverOn};
	}

	std::optional<core::pointi> pointer()
	{
		Window root = 0;
		Window child = 0;
		int x = 0;
		int y = 0;
		int window_x = 0;
		int window_y = 0;
		unsigned int buttons = 0;
		if (!_query_pointer(_display, _root, &root, &child, &x, &y, &window_x, &window_y, &buttons))
			return std::nullopt;
		return core::pointi{x, y};
	}

private:
	template <class function> static bool bind(void* const library, const char* const name, function& target)
	{
		target = reinterpret_cast<function>(dlsym(library, name));
		return target != nullptr;
	}

	void* _x11 = nullptr;
	void* _xss = nullptr;
	decltype(&XOpenDisplay) _open_display = nullptr;
	decltype(&XCloseDisplay) _close_display = nullptr;
	decltype(&XDefaultRootWindow) _default_root = nullptr;
	decltype(&XQueryPointer) _query_pointer = nullptr;
	decltype(&XScreenSaverQueryExtension) _query_extension = nullptr;
	decltype(&XScreenSaverQueryInfo) _query_info = nullptr;
	Display* _display = nullptr;
	Window _root = 0;
#else
	std::optional<state> query() { return std::nullopt; }
	std::optional<core::pointi> pointer() { return std::nullopt; }
#endif
};

#ifdef ERGO_ACTIVE_X11
namespace
{
	std::string_view environment(const char* const name)
	{
		const char* const value = std::getenv(name);
		return value ? value : "";
	}

	// Xwayland, the X server of a Wayland session, sees only the input its own clients are given.
	bool x11_session()
	{
		const auto type = environment("XDG_SESSION_TYPE");
		if (!type.empty()) return type == "x11";
		return environment("WAYLAND_DISPLAY").empty() && !environment("DISPLAY").empty();
	}
}
#endif

std::shared_ptr<x11_activity> open_x11_activity()
{
#ifdef ERGO_ACTIVE_X11
	if (!x11_session()) return nullptr;
	auto activity = std::make_shared<x11_activity>();
	if (activity->open()) return activity;
#endif
	return nullptr;
}

namespace
{
	// When the server last saw input, on this process's clock: now, less how long it has been idle. The server
	// keeps time of its own, so two readings of one input differ by how long its answers took to come back.
	std::optional<std::chrono::steady_clock::time_point> last_input(x11_activity& x11)
	{
		const auto state = x11.query();
		if (!state) return std::nullopt;
		return std::chrono::steady_clock::now() - std::chrono::milliseconds(state->idle_ms);
	}
}

linux_input_monitor::linux_input_monitor(std::shared_ptr<x11_activity> x11) : _x11(std::move(x11))
{
	// The first sample sets the mark the rest are measured from: the idle time is not read before then, while
	// the application's own start-up - its display and windows - may still reset it.
	if (const auto pointer = _x11 ? _x11->pointer() : std::nullopt) _last_pointer = *pointer;
}

input_sample linux_input_monitor::sample()
{
	if (!_x11) return {.known = false};
	const auto latest = last_input(*_x11);
	if (!latest) return {.known = false};
	const auto previous = std::exchange(_last_input, latest);

	// As on Windows, input since the last sample is counted once, and as the mouse's only if the pointer moved.
	constexpr auto margin = std::chrono::milliseconds(20);
	if (!previous || *latest <= *previous + margin) return {};
	const auto pointer = _x11->pointer();
	const bool moved = pointer && *pointer != _last_pointer;
	if (pointer) _last_pointer = *pointer;
	const auto input = classify_input(true, moved, pointer.has_value(), false);
	return {.mouse = input.mouse, .keyboard = input.keyboard};
}
