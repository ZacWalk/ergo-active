// app-services.h - Compile-time C++20 concept seams between the dashboard and the system's services.
//
// The dashboard talks to these small concepts with zero virtual dispatch. Their monitoring
// implementations live in win-services.h and linux-services.h; generic files, settings, clipboard
// and tray behavior belongs to libdesktop's platform layer.

#pragma once

#include "libdesktop/core.h"

#include <concepts>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

struct input_sample
{
	int64_t mouse = 0;
	int64_t keyboard = 0;
	// False where the system does not report other programs' input: the sample says nothing of use or rest.
	bool known = true;
};

template <class T>
concept input_monitor_like = requires(T& m) {
	{ m.sample() } -> std::same_as<input_sample>;
};

template <class T>
concept uptime_service_like = requires(T& u) {
	{ u.milliseconds() } -> std::convertible_to<uint64_t>;
};

template <class T>
concept session_monitor_like = requires(T& s, const T& cs, bool locked) {
	s.poll();
	{ cs.is_locked() } -> std::convertible_to<bool>;
	s.set_locked(locked);
};

template <class T>
concept settings_store_like = requires(const T& s, int min_v, int max_v, int fallback, int delay) {
	{ s.load_delay(min_v, max_v, fallback) } -> std::convertible_to<int>;
	{ s.save_delay(delay) } -> std::convertible_to<bool>;
	{ s.diagnostics() } -> std::convertible_to<std::string>;
};

template <class T>
concept clipboard_service_like = requires(T& c, const T& cc, std::string_view sv) {
	{ cc.text() } -> std::convertible_to<std::string>;
	{ c.set_text(sv) } -> std::convertible_to<bool>;
};

template <class T>
concept tray_service_like = requires(T& t, const T& ct, std::function<void()> restore,
                                     std::function<void(core::pointi, bool)> menu, std::function<void()> end_session,
                                     int level, std::string_view sv) {
	{ t.install(std::move(restore), std::move(menu), std::move(end_session)) } -> std::convertible_to<bool>;
	t.uninstall();
	t.update_urgency(level);
	t.update_tooltip(sv);
	t.show_balloon(sv, sv, sv);
	{ ct.diagnostics() } -> std::convertible_to<std::string>;
};

template <class Input, class Uptime, class Session, class Settings, class Clipboard, class Tray>
	requires input_monitor_like<Input> && uptime_service_like<Uptime> && session_monitor_like<Session> &&
             settings_store_like<Settings> && clipboard_service_like<Clipboard> && tray_service_like<Tray>
struct dashboard_services
{
	using input_type = Input;
	using uptime_type = Uptime;
	using session_type = Session;
	using settings_type = Settings;
	using clipboard_type = Clipboard;
	using tray_type = Tray;
};
