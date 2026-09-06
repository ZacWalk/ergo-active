// ui-frame.h - libdesktop-backed dashboard presentation and event policy.
//
// The dashboard gives ui::shell its menus and is the content under them: its
// charts and cards draw on a canvas through render::draw_context, with the
// slider and numeric editor placed over it. The shell owns the window and,
// in its tree, the dashboard.

#pragma once

#include "libdesktop/platform.h"
#include "libdesktop/ui.h"
#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/shell.h"

#include "app-services.h"
#include "data.h"
#include "dashboard-layout.h"
#include "dashboard-policy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The dashboard: the content under the shell's menu bar, which holds what it shows - the canvas its charts and cards
// draw on, with the slider and the numeric editor placed over it - and the reminder policy behind them. It asks for
// no size of its own, so it fills what the menu bar leaves, and places what it holds itself.
template <class Services> class main_frame final : public ui::element
{
public:
	using input_type = typename Services::input_type;
	using uptime_type = typename Services::uptime_type;
	using session_type = typename Services::session_type;
	using settings_type = typename Services::settings_type;
	using clipboard_type = typename Services::clipboard_type;
	using tray_type = typename Services::tray_type;

	static constexpr int MinDelay = 20;
	static constexpr int MaxDelay = 120;
	static constexpr uint32_t TimerId = 1;
	static constexpr double TimerPeriodSeconds = 10.0;
	static constexpr int TimerGap = usage_data::TimerGap;
	static constexpr int FlushIntervalTicks = 5 * TimerGap;

	template <activity_store_like Store>
	main_frame(Store& store, input_type& input, uptime_type& clock, session_type& session, settings_type& settings,
	           clipboard_type& clipboard, tray_type& tray) :
		_usage(&store), _daily(&store), _input(input), _clock(clock), _session(session), _settings(settings),
		_clipboard(clipboard), _tray(tray),
		_delay_control(MinDelay, MaxDelay, settings.load_delay(MinDelay, MaxDelay, 50))
	{
		padding = {0, 0};
		margin = {0, 0};
		_canvas = std::make_unique<ui::canvas_element>([this](render::draw_context& dc, const core::recti area)
		{
			ui::offset_draw_context local(dc, area.top_left());
			paint_dashboard(local, area.extent());
		});
		_slider = ui::slider(_delay_control.value(), MinDelay, MaxDelay, [this](const int value, const bool tracking)
		{
			_delay_control.set_value(value);
			_slider_dragging = tracking;
			_editor_selected = false;
			sync_editor_from_delay();
			if (!tracking) _slider_dragging = false;
			window().invalidate();
		});
		_edit = make_delay_edit();
		install_menu();

		if (!_usage.last_storage_error().empty()) report_persistence_error("usage", _usage.last_storage_error());
		if (!_daily.last_storage_error().empty()) report_persistence_error("history", _daily.last_storage_error());
	}

	~main_frame() override
	{
		if (!_shutdown_flushed) flush();
		_tray.uninstall();
	}

	main_frame(const main_frame&) = delete;
	main_frame& operator=(const main_frame&) = delete;

	// The shell's menu bar.
	const std::vector<ui::command_ptr>& menus() const { return _menus; }

	// As an element: the canvas first, so the controls draw over its presentation.
	core::sizei measure(render::measure_context&, const int) const override { return {}; }
	void layout(render::measure_context& mc, const core::recti bounds_in) override
	{
		bounds = bounds_in;
		layout_content(mc, bounds_in);
	}
	void visit_children(core::function_ref<void(ui::element&)> visit) const override
	{
		visit(*_canvas);
		visit(*_slider);
		visit(*_edit);
	}
	void dispatch_event(const ui::element_event& event) override
	{
		visit_children([&event](ui::element& part) { part.dispatch_event(event); });
	}
	void hover(ui::interaction_context& ic) override
	{
		visit_children([&ic](ui::element& part) { part.hover(ic); });
	}
	void tooltip(ui::hover_bubble& hover, const core::pointi loc, const core::pointi element_offset) const override
	{
		visit_children([&](const ui::element& part)
		{
			if (part.is_visible() && part.bounds.offset(element_offset).contains(loc))
				part.tooltip(hover, loc, element_offset);
		});
	}

	// The window it is shown in, which its reminders and commands show, hide and close; known by its id, so the
	// dashboard never reaches a window that has gone.
	void attach(ui::window_frame& shown_in)
	{
		_window = shown_in.id();
		_last_timer_ms = _clock.milliseconds();
		if (_usage.take_break_while_closed()) _daily.record_break();
		// The tray outlives the dashboard, which it calls back only while the dashboard is there.
		_tray_installed = _tray.install(_scope.guard([this] { restore(); }),
		                                _scope.guard([this](const core::pointi point, const bool keyboard_anchor)
		{ show_tray_menu(point, keyboard_anchor); }),
		                                _scope.guard([this] { flush(); }));
		if (!_tray_installed) core::log("ergo-active", "tray service unavailable: " + _tray.diagnostics());
		// Nothing would bring back a window hidden with no tray icon to restore it from.
		_hide_command->visible = _tray_installed;
	}

	// Without one the dashboard closes rather than hides, and reminds in its window and title.
	bool tray_available() const { return _tray_installed; }

	void hide() { window().show(false); }

	void restore()
	{
		auto& w = window();
		w.show(true);
		w.focus();
		w.invalidate();
	}

	void request_close(const bool skip_prompt = false)
	{
		// Menu and tray exits are explicit commands; only a user-initiated window close asks.
		if (skip_prompt) _skip_close_prompt = true;
		window().close();
	}

	void mark_session_ending()
	{
		// Windows asks can_exit during logoff, so remember the synchronous notification first.
		_session_ending = true;
		flush();
	}

	bool take_skip_close_prompt()
	{
		const bool result = _session_ending || _skip_close_prompt;
		_skip_close_prompt = false;
		return result;
	}

	bool editor_focused() const { return _edit->is_focused(); }
	void focus_changed(bool has_focus, ui::control* child);

	// What an agent session's ui_state says the dashboard shows; today's figures move with every sample, so they are
	// its status. And the slider and the box beside it, named by what they set.
	std::string agent_view(core::json::writer& json) const;
	std::string agent_summary(core::json::writer& json, int bucket_minutes) const;
	std::string agent_history(core::json::writer& json, int max_days) const;
	int set_break_interval(int minutes);
	bool agent_describe(const ui::element& e, ui::agent_element& description) const;

	void on_timer();
	void flush();

#if defined(ERGO_ACTIVE_TESTS)
	[[nodiscard]] std::string test_editor_text() const { return _edit->text(); }
	[[nodiscard]] int test_delay_value() const { return _delay_control.value(); }
	[[nodiscard]] int test_slider_value() const { return _slider->value(); }
	[[nodiscard]] bool test_editor_has_selection() const { return _editor_selected; }
	[[nodiscard]] bool test_slider_dragging() const { return _slider_dragging; }
	void test_editor_changed(std::string_view value) { editor_changed(value); }
	void test_mark_session_ending() { mark_session_ending(); }
	[[nodiscard]] bool test_take_skip_close_prompt() { return take_skip_close_prompt(); }
	[[nodiscard]] int test_keyboard_ticks() const { return _daily.today().keyboard_ticks; }
	[[nodiscard]] int test_locked_ticks() const { return _daily.today().locked_ticks; }
	[[nodiscard]] int test_break_count() const { return _daily.today().break_count; }
	[[nodiscard]] int test_idle_ticks() const { return _daily.today().idle_ticks; }
	[[nodiscard]] bool test_hide_offered() const { return _hide_command->visible; }
#endif

private:
	static constexpr core::color32 BackgroundColor = core::rgba(0x1A, 0x1A, 0x2E);
	static constexpr core::color32 SurfaceColor = core::rgba(0x24, 0x24, 0x3A);
	static constexpr core::color32 AccentColor = core::rgba(0x3A, 0x9B, 0xDC);
	static constexpr core::color32 TextColor = core::rgba(0xE0, 0xE0, 0xE0);
	static constexpr core::color32 DimTextColor = core::rgba(0x80, 0x80, 0x98);
	static constexpr core::color32 GraphBorderColor = core::rgba(0x3A, 0x3A, 0x4A);
	static constexpr core::color32 GreenColor = core::rgba(0x4E, 0xC9, 0x6F);
	static constexpr core::color32 YellowColor = core::rgba(0xE0, 0xA0, 0x20);
	static constexpr core::color32 RedColor = core::rgba(0xE0, 0x40, 0x40);
	static constexpr core::color32 ChartMouseColor = core::rgba(0xE8, 0x8D, 0x2A);
	static constexpr core::color32 PieOffColor = core::rgba(0x30, 0x30, 0x42);
	// What the activity graph shades behind a whole break, and its legend's swatch: a quarter of the way from the
	// background to green.
	static constexpr core::color32 BreakBandColor = core::rgba(0x27, 0x46, 0x3E);
	// Text sizes in pixels at 100%: what the dashboard says at a glance is largest.
	static constexpr int TitleTextSize = 30;
	static constexpr int ValueTextSize = 22;
	static constexpr int ScoreTextSize = 20;
	static constexpr int NoticeTextSize = 15;
	static constexpr int LabelTextSize = 13;
	static constexpr int CaptionTextSize = 12;
	static constexpr int SemiBold = 600;
	static constexpr std::string_view ActivityUnknownNotice =
		"This desktop does not report keyboard and mouse activity";

	usage_data _usage;
	daily_stats _daily;
	input_type& _input;
	uptime_type& _clock;
	session_type& _session;
	settings_type& _settings;
	clipboard_type& _clipboard;
	tray_type& _tray;
	ui::frame_id _window = 0;
	std::unique_ptr<ui::canvas_element> _canvas;
	ui::slider_control_ptr _slider;
	ui::edit_ptr _edit;
	std::vector<ui::command_ptr> _menus;
	ui::command_ptr _hide_command;
	delay_control _delay_control;
	dashboard_layout _layout;
	double _dpi = 1.0;
	uint64_t _last_timer_ms = 0;
	bool _slider_dragging = false;
	bool _editor_selected = false;
	bool _skip_close_prompt = false;
	bool _session_ending = false;
	bool _tray_installed = false;
	bool _activity_known = true;
	int _last_balloon_ticks = 0;
	int _posture_tip_index = 0;
	int _ticks_since_flush = 0;
	bool _shutdown_flushed = false;
	std::string _reported_persistence_error;
	// The last reminder, shown in the window where there is no tray to show it, and the title that
	// carries the tray tooltip's status there.
	std::string _notice;
	std::string _title;
	// What the menus and the tray, which outlast the dashboard, call back through: last, so it goes first.
	platform::ui_scope _scope;

	// The window attach named while it stands; before then, and once it has gone, ui::no_frame(), whose answers
	// change nothing.
	ui::window_frame& window() const
	{
		auto* const found = ui::find_frame(_window);
		return found ? static_cast<ui::window_frame&>(*found) : ui::no_frame();
	}

	static int scale(double dpi, double value) { return dashboard_layout::scale(dpi, value); }
	static core::recti to_platform_rect(const dashboard_rect& rect)
	{
		return {rect.left, rect.top, rect.right, rect.bottom};
	}
	render::font_face font(int logical_size, int weight = 400) const
	{
		render::font_desc desc;
		desc.family = "Calibri";
		desc.size = std::max(1, scale(_dpi, logical_size));
		desc.weight = weight;
		return render::make_font(desc);
	}
	static core::color32 blend(core::color32 base, core::color32 tint, float amount)
	{
		return core::lerp(base, tint, std::clamp(amount, 0.0f, 1.0f));
	}
	static void fill_rounded(render::draw_context& draw, const dashboard_rect& rect, core::color32 color, int radius)
	{
		if (rect.width() <= 0 || rect.height() <= 0) return;
		draw.draw_rounded_rect(to_platform_rect(rect), core::color(color), radius);
	}

	// Text over what is already drawn, so a label on a card or a panel shows the card's own colour around it.
	static void draw_text_box(render::draw_context& draw, std::string_view text, render::font_face text_font,
	                          const dashboard_rect& rect, core::color32 text_color, bool center = false,
	                          bool right = false, bool vertical_center = false)
	{
		if (text.empty() || rect.width() <= 0 || rect.height() <= 0) return;
		const auto extent = draw.measure_text(text, text_font, render::text_style::single_line,
		                                      std::numeric_limits<int>::max());
		int x = rect.left;
		if (center) x = rect.left + (rect.width() - extent.cx) / 2;
		else if (right) x = rect.right - extent.cx;
		int y = rect.top;
		if (vertical_center) y = rect.top + (rect.height() - extent.cy) / 2;
		const core::recti clip{x, y, x + std::max(1, extent.cx), y + std::max(1, extent.cy)};
		draw.draw_text(text, clip, text_font, render::text_style::single_line, core::color(text_color), {});
	}

	ui::edit_ptr make_delay_edit()
	{
		ui::edit_styles styles;
		styles.number = true;
		styles.align_center = true;
		styles.rounded_corners = false;
		styles.select_all_on_focus = true;
		styles.font = render::font_face::dialog;
		auto edit = ui::text_input(_delay_control.text(), [this](const std::string& value) { editor_changed(value); },
		                           styles);
		edit->set_background(SurfaceColor);
		return edit;
	}

	void editor_changed(std::string_view value)
	{
		std::string filtered;
		for (const char c : value)
			if (c >= '0' && c <= '9') filtered.push_back(c);
		if (_edit && filtered != value) _edit->text(filtered);
		_delay_control.text_changed(filtered);
		// The slider follows what is typed, so the two never disagree.
		if (_slider) _slider->value(_delay_control.value());
		_editor_selected = false;
		window().invalidate();
	}

	void install_menu()
	{
		// The menus are the shell's, which keeps them after the dashboard has gone.
		auto hide_command = std::make_shared<ui::command>();
		hide_command->id = "file_hide_to_tray";
		hide_command->text = "Hide to tray";
		hide_command->invoke = _scope.guard([this] { hide(); });
		auto exit_command = std::make_shared<ui::command>();
		exit_command->id = "file_exit";
		exit_command->text = "Exit";
		exit_command->invoke = _scope.guard([this] { request_close(true); });
		auto file = std::make_shared<ui::command>();
		file->text = "&File";
		file->menu = [hide_command, exit_command]
		{
			return std::vector<ui::command_ptr>{hide_command, exit_command};
		};
		_hide_command = hide_command;
		_menus = {file};
	}

	void show_tray_menu(core::pointi screen_position, bool)
	{
		auto restore_command = std::make_shared<ui::command>();
		restore_command->text = "Restore";
		restore_command->invoke = [this]
		{
			restore();
		};
		auto exit_command = std::make_shared<ui::command>();
		exit_command->text = "Exit";
		exit_command->invoke = [this]
		{
			request_close(true);
		};
		window().track_menu({screen_position.x, screen_position.y, screen_position.x + 1, screen_position.y + 1},
		                    {restore_command, exit_command});
	}

	void sync_editor_from_delay()
	{
		if (_edit) _edit->text(_delay_control.text());
	}

	void report_persistence_error(std::string_view what, std::string_view diagnostic)
	{
		const std::string message = std::format("ergo-active {} persistence failed: {}", what, diagnostic);
		if (message != _reported_persistence_error)
		{
			_reported_persistence_error = message;
			core::log("ergo-active", message);
		}
	}

	void show_break_balloon(int last_break)
	{
		static constexpr std::string_view tips[] = {
			"Roll your shoulders back and down",
			"Stretch your wrists - extend and flex",
			"Adjust your chair so feet are flat on the floor",
			"Blink deliberately - your eyes need moisture",
			"Stand up and stretch your legs",
			"Look away from the screen at something distant",
			"Relax your jaw and unclench your teeth",
			"Check your posture - sit up straight",
		};
		const auto message = std::format("You have not had a 3 minute break for {} or more minutes!", last_break);
		const auto posture = tips[_posture_tip_index++ % std::size(tips)];
		const auto tip = std::format("{}\n{}", message, posture);
		_tray.show_balloon("ergo-active - Take a Break!", tip, message);
		if (!_tray_installed) set_notice(std::format("Take a break! {}.", posture));
		_last_balloon_ticks = 0;
	}

	void show_eye_reminder()
	{
		_tray.show_balloon("ergo-active - 20-20-20 Rule",
		                   "Look at something 20 feet away for 20 seconds.\nYour eyes will thank you!",
		                   "Eye break reminder");
		if (!_tray_installed) set_notice("Look at something 20 feet away for 20 seconds.");
		_last_balloon_ticks = 0;
	}

	void set_notice(std::string text)
	{
		_notice = std::move(text);
		window().invalidate();
	}

	// Opaque, or with each pixel's own straight alpha where `alpha` is set, so what is clear shows what is under it.
	static core::surface_ptr make_surface(int width, int height, const std::vector<core::color32>& pixels,
	                                      const bool alpha = false)
	{
		if (width <= 0 || height <= 0) return {};
		const auto surface = std::make_shared<core::surface>();
		surface->alloc({width, height}, alpha ? core::pixel_format::bgra8 : core::pixel_format::bgrx8);
		for (int y = 0; y < height; ++y)
		{
			auto* const row = reinterpret_cast<core::color32*>(surface->pixels_line(y));
			for (int x = 0; x < width; ++x)
			{
				const auto pixel = pixels[static_cast<size_t>(y) * width + x];
				row[x] = core::abgr(pixel, alpha ? core::get_a(pixel) : 0);
			}
		}
		return surface;
	}

	void layout_content(render::measure_context& mc, core::recti area);
	void paint_dashboard(render::draw_context& draw, core::sizei extent);
	void draw_heading(render::draw_context& draw, const dashboard_rect& panel, std::string_view text);
	void draw_swatch(render::draw_context& draw, core::recti square, core::color32 color, bool hollow) const;
	void draw_graph(render::draw_context& draw, const dashboard_rect& panel);
	void draw_pie(render::draw_context& draw, const dashboard_rect& panel);
	void draw_pie_bitmap(render::draw_context& draw, const dashboard_rect& rect, const float* segments,
	                     const core::color32* colors, int count);
	static core::color32 pixel_lerp(core::color32 a, core::color32 b, int t256)
	{
		return core::lerp(a, b, std::clamp(static_cast<float>(t256) / 255.0f, 0.0f, 1.0f));
	}
};

template <activity_store_like Store, input_monitor_like Input, uptime_service_like Uptime, session_monitor_like Session,
          settings_store_like Settings, clipboard_service_like Clipboard, tray_service_like Tray>
main_frame(Store&, Input&, Uptime&, Session&, Settings&, Clipboard&, Tray&)
	-> main_frame<dashboard_services<Input, Uptime, Session, Settings, Clipboard, Tray>>;

template <class Services>
inline void main_frame<Services>::layout_content(render::measure_context& mc, const core::recti area)
{
	_dpi = mc.scale_factor > 0.0 ? mc.scale_factor : 1.0;
	_layout = dashboard_layout::measure(area.width(), area.height(), _dpi);
	_canvas->layout(mc, area);
	_slider->layout(mc, to_platform_rect(_layout.slider).offset(area.top_left()));
	_edit->layout(mc, to_platform_rect(_layout.edit).offset(area.top_left()));
}

template <class Services>
inline void main_frame<Services>::focus_changed(const bool has_focus, ui::control* const child)
{
	if (child == _edit.get())
	{
		if (has_focus) _editor_selected = true;
		else
		{
			_delay_control.commit();
			sync_editor_from_delay();
			_editor_selected = false;
		}
	}
	window().invalidate();
}

template <class Services> inline std::string main_frame<Services>::agent_view(core::json::writer& json) const
{
	const auto& today = _daily.today();
	const int interval = _delay_control.value();
	const int next_break = _usage.get_minutes_until_warning(interval);
	json.integer("break_interval_minutes", interval);
	json.boolean("activity_known", _activity_known);
	if (!_notice.empty()) json.text("notice", _notice);
	json.key("status")
		.object()
		.integer("score", today.score)
		.integer("active_minutes", today.active_minutes)
		.integer("next_break_minutes", next_break)
		.integer("breaks", today.break_count)
		.integer("longest_stretch_minutes", today.longest_stretch)
		.integer("micro_pauses", today.micro_pauses)
		.end_object();
	auto text = std::format("Score {}: active {}h {}m today, next break in {}m, {} breaks, longest stretch {}m, {} "
	                        "micro-pauses. Break interval {} minutes.",
	                        today.score, today.active_minutes / 60, today.active_minutes % 60, next_break,
	                        today.break_count, today.longest_stretch, today.micro_pauses, interval);
	if (!_activity_known) text += std::format("\n{}.", ActivityUnknownNotice);
	if (!_notice.empty()) text += "\n" + _notice;
	return text;
}

template <class Services>
inline std::string main_frame<Services>::agent_summary(core::json::writer& json, const int bucket_minutes) const
{
	const auto& today = _daily.today();
	const int interval = _delay_control.value();
	const int since_break = _usage.get_last_break_minutes();
	const int next_break = _usage.get_minutes_until_warning(interval);
	const int urgency = _usage.get_urgency_level(interval);
	const char* urgency_name = urgency == 2 ? "overdue" : urgency == 1 ? "approaching" : "ok";

	std::string date_str;
	for (const wchar_t c : today.date)
	{
		if (c == L'\0') break;
		date_str += static_cast<char>(c);
	}

	const int bucket = std::clamp(bucket_minutes, 5, 60);
	const int ticks_per_bucket = bucket * TicksPerMinute;
	const int total_ticks = usage_data::MaxMinutes * TicksPerMinute;
	const auto* const uses = _usage.get_uses();
	const auto* const breaks = _usage.get_break_markers();

	json.text("date", date_str)
		.integer("score", today.score)
		.integer("active_minutes", today.active_minutes)
		.integer("minutes_since_break", since_break)
		.integer("next_break_minutes", next_break)
		.text("urgency", urgency_name)
		.integer("break_interval_minutes", interval)
		.integer("breaks", today.break_count)
		.integer("longest_stretch_minutes", today.longest_stretch)
		.integer("micro_pauses", today.micro_pauses)
		.number("keyboard_minutes", std::round(today.keyboard_ticks * 10.0 / TicksPerMinute) / 10.0)
		.number("mouse_minutes", std::round(today.mouse_ticks * 10.0 / TicksPerMinute) / 10.0)
		.number("idle_minutes", std::round(today.idle_ticks * 10.0 / TicksPerMinute) / 10.0)
		.number("locked_minutes", std::round(today.locked_ticks * 10.0 / TicksPerMinute) / 10.0)
		.boolean("activity_known", _activity_known)
		.integer("bucket_minutes", bucket)
		.key("timeline")
		.array();

	// Emit oldest-to-newest buckets covering the 4-hour rolling window.
	for (int end_tick = total_ticks; end_tick > 0; end_tick -= ticks_per_bucket)
	{
		const int start_tick = std::max(0, end_tick - ticks_per_bucket);
		int kbd = 0, mouse = 0, brk = 0;
		for (int t = start_tick; t < end_tick; ++t)
		{
			if (uses[t].keyboard > 0) ++kbd;
			if (uses[t].mouse > 0) ++mouse;
			if (breaks[t] != 0) ++brk;
		}
		json.object()
			.integer("minutes_ago", end_tick / TicksPerMinute)
			.integer("keyboard_ticks", kbd)
			.integer("mouse_ticks", mouse)
			.integer("break_ticks", brk)
			.end_object();
	}
	json.end_array();

	return std::format(
		"{}: score {}, active {}m, next break in {}m ({}), {} breaks, max stretch {}m, {} micro-pauses, interval {}m.",
		date_str, today.score, today.active_minutes, next_break, urgency_name, today.break_count, today.longest_stretch,
		today.micro_pauses, interval);
}

template <class Services>
inline std::string main_frame<Services>::agent_history(core::json::writer& json, const int max_days) const
{
	const auto& all = _daily.history();
	const size_t count = std::min(all.size(), static_cast<size_t>(std::clamp(max_days, 1, daily_stats::MaxHistory)));
	const size_t first = all.size() - count;

	int sum_score = 0;
	int sum_active = 0;
	int sum_breaks = 0;
	json.integer("days", static_cast<int64_t>(count)).key("records").array();
	std::string text = std::format("{} day{} of activity history:", count, count == 1 ? "" : "s");
	for (size_t i = first; i < all.size(); ++i)
	{
		const auto& r = all[i];
		std::string date_str;
		for (const wchar_t c : r.date)
		{
			if (c == L'\0') break;
			date_str += static_cast<char>(c);
		}
		sum_score += r.score;
		sum_active += r.active_minutes;
		sum_breaks += r.break_count;
		json.object()
			.text("date", date_str)
			.integer("score", r.score)
			.integer("active_minutes", r.active_minutes)
			.integer("breaks", r.break_count)
			.integer("longest_stretch_minutes", r.longest_stretch)
			.integer("micro_pauses", r.micro_pauses)
			.number("keyboard_minutes", std::round(r.keyboard_ticks * 10.0 / TicksPerMinute) / 10.0)
			.number("mouse_minutes", std::round(r.mouse_ticks * 10.0 / TicksPerMinute) / 10.0)
			.number("idle_minutes", std::round(r.idle_ticks * 10.0 / TicksPerMinute) / 10.0)
			.number("locked_minutes", std::round(r.locked_ticks * 10.0 / TicksPerMinute) / 10.0)
			.end_object();
		text += std::format("\n  {}: score {}, active {}m, {} breaks, max stretch {}m", date_str, r.score,
		                    r.active_minutes, r.break_count, r.longest_stretch);
	}
	json.end_array();
	const double avg_score = count > 0 ? static_cast<double>(sum_score) / static_cast<double>(count) : 0.0;
	const double avg_active = count > 0 ? static_cast<double>(sum_active) / static_cast<double>(count) : 0.0;
	json.number("average_score", std::round(avg_score * 10.0) / 10.0)
		.number("average_active_minutes", std::round(avg_active * 10.0) / 10.0)
		.integer("total_breaks", sum_breaks);
	return text;
}

template <class Services> inline int main_frame<Services>::set_break_interval(const int minutes)
{
	const int clamped = std::clamp(minutes, MinDelay, MaxDelay);
	_delay_control.set_value(clamped);
	if (_slider) _slider->value(clamped);
	sync_editor_from_delay();
	_editor_selected = false;
	window().invalidate();
	return _delay_control.value();
}

template <class Services>
inline bool main_frame<Services>::agent_describe(const ui::element& e, ui::agent_element& description) const
{
	if (&e != _slider.get() && &e != _edit.get()) return false;
	description.label = "Break interval";
	return true;
}

template <class Services> inline void main_frame<Services>::flush()
{
	if (!_usage.flush()) report_persistence_error("usage", _usage.last_storage_error());
	if (!_daily.flush()) report_persistence_error("history", _daily.last_storage_error());
	if (!_settings.save_delay(_delay_control.value())) report_persistence_error("settings", _settings.diagnostics());
}

template <class Services> inline void main_frame<Services>::on_timer()
{
	const uint64_t now = _clock.milliseconds();
	const uint64_t elapsed = now >= _last_timer_ms ? now - _last_timer_ms : 0;
	const uint64_t timer_period_ms = static_cast<uint64_t>(TimerPeriodSeconds * 1000.0);
	const uint64_t periods = elapsed / timer_period_ms;
	if (periods == 0) return;
	_last_timer_ms += periods * timer_period_ms;
	if (periods >= 2)
	{
		const bool was_current_day = _daily.is_current_day();
		if (_usage.age(static_cast<int64_t>(periods) - 1).break_completed && was_current_day) _daily.record_break();
	}
	_session.poll();
	const auto input = _input.sample();
	// Activity the system does not report is neither use nor rest: nothing is recorded and no reminder is due.
	_activity_known = input.known;
	if (input.known)
	{
		const bool locked = _session.is_locked();
		const auto events = _usage.step(locked ? 0 : input.mouse, locked ? 0 : input.keyboard);
		++_last_balloon_ticks;
		_daily.record_tick({.keyboard = !locked && input.keyboard > 0,
		                    .mouse = !locked && input.mouse > 0,
		                    .locked = locked,
		                    .stretch_minutes = _usage.get_last_break_minutes(),
		                    .break_interval = _delay_control.value()});
		if (events.break_completed)
		{
			_daily.record_break();
			_notice.clear();
		}
		if (events.micro_pause) _daily.record_micro_pause();
	}

	const int delay = _delay_control.value();
	const int last_break = _usage.get_last_break_minutes();
	if (input.known && _last_balloon_ticks / TimerGap > 3 && _usage.is_active())
	{
		switch (choose_reminder(true, last_break, delay, _usage.should_show_eye_reminder()))
		{
		case reminder_kind::break_warning: show_break_balloon(last_break); break;
		case reminder_kind::eye_strain: show_eye_reminder(); break;
		case reminder_kind::none: break;
		}
	}
	_tray.update_urgency(urgency_level(last_break, delay));
	const int overdue = last_break - delay;
	const auto status = !_activity_known ? std::string("ergo-active")
	                    : overdue > 0    ? std::format("ergo-active - Break overdue by {}m | Score: {}", overdue,
	                                                   _daily.today().score)
	                                     : std::format("ergo-active - Next break in {}m | Score: {}", -overdue,
	                                                   _daily.today().score);
	_tray.update_tooltip(status);
	auto& shown_in = window();
	if (!_tray_installed && _window != 0 && status != _title)
	{
		_title = status;
		shown_in.title(_title);
	}
	if (++_ticks_since_flush >= FlushIntervalTicks)
	{
		_ticks_since_flush = 0;
		flush();
	}
	if (shown_in.is_visible()) shown_in.invalidate();
}

template <class Services>
inline void main_frame<Services>::paint_dashboard(render::draw_context& draw, const core::sizei extent)
{
	draw.clear(core::color(BackgroundColor));
	// The space the layout leaves at either side of the window.
	const int edge = static_cast<int>(_layout.margin);
	const int content_width = std::max(0, extent.cx - edge * 2);
	const int title_height = scale(_dpi, 48.0);
	const int title_bottom = edge + title_height;
	const auto title_font = font(TitleTextSize, SemiBold);
	const auto score_font = font(ScoreTextSize, SemiBold);
	const auto value_font = font(ValueTextSize, SemiBold);
	const auto label_font = font(LabelTextSize);
	const auto caption_font = font(CaptionTextSize);

	draw_text_box(draw, "ergo-active", title_font, {edge, 0, edge + content_width, title_bottom}, AccentColor, false,
	              false, true);
	const auto& today = _daily.today();
	const core::color32 score_color = today.score < 50 ? RedColor : today.score < 75 ? YellowColor : GreenColor;
	const auto score = std::format("Score: {}", today.score);
	draw_text_box(draw, score, score_font, {edge, 0, edge + content_width, title_bottom}, score_color, false, true,
	              true);

	// Between the title and the score, what a tray would have shown: the last reminder, or that there is no
	// activity to show.
	const std::string_view notice = _activity_known ? std::string_view(_notice) : ActivityUnknownNotice;
	if (!notice.empty())
	{
		const int unbounded = std::numeric_limits<int>::max();
		const auto title_extent = draw.measure_text("ergo-active", title_font, render::text_style::single_line,
		                                            unbounded);
		const auto score_extent = draw.measure_text(score, score_font, render::text_style::single_line, unbounded);
		const int gap = scale(_dpi, 16.0);
		const dashboard_rect area{edge + title_extent.cx + gap, 0, edge + content_width - score_extent.cx - gap,
		                          title_bottom};
		if (area.width() > 0)
		{
			render::scoped_clip clip(draw, to_platform_rect(area));
			draw_text_box(draw, notice, font(NoticeTextSize), area, YellowColor, true, false, true);
		}
	}

	const int cards_y = title_bottom + scale(_dpi, 6.0);
	const int card_height = scale(_dpi, 64.0);
	const int card_gap = scale(_dpi, 6.0);
	const int card_width = std::max(1, (content_width - card_gap * 3) / 4);
	// clang-format off
	const std::array<std::pair<std::string, core::color32>, 4> cards = {{
		{std::format("{}h {}m", today.active_minutes / 60, today.active_minutes % 60), TextColor},
		{std::format("{}m", _usage.get_minutes_until_warning(_delay_control.value())),
		 _usage.get_minutes_until_warning(_delay_control.value()) <= 5 ? RedColor :
		 _usage.get_minutes_until_warning(_delay_control.value()) <= 10 ? YellowColor : GreenColor},
		{std::format("{}", today.break_count), GreenColor},
		{std::format("{}m", today.longest_stretch),
		 today.longest_stretch > _delay_control.value() ? RedColor :
		 today.longest_stretch > _delay_control.value() * 3 / 4 ? YellowColor : TextColor},
	}};
	// clang-format on
	constexpr std::array<std::string_view, 4> card_labels = {"ACTIVE TODAY", "NEXT BREAK", "BREAKS", "MAX STRETCH"};
	for (int i = 0; i < 4; ++i)
	{
		const dashboard_rect card = {edge + i * (card_width + card_gap), cards_y,
		                             edge + i * (card_width + card_gap) + card_width, cards_y + card_height};
		const int inset = scale(_dpi, 8.0);
		const int label_bottom = card.top + scale(_dpi, 24.0);
		fill_rounded(draw, card, SurfaceColor, scale(_dpi, 6.0));
		draw_text_box(draw, card_labels[i], caption_font,
		              {card.left + inset, card.top + scale(_dpi, 4.0), card.right - inset, label_bottom}, DimTextColor,
		              true, false, true);
		draw_text_box(draw, cards[i].first, value_font,
		              {card.left + inset, label_bottom, card.right - inset, card.bottom - scale(_dpi, 6.0)},
		              cards[i].second, true, false, true);
	}

	const int content_top = cards_y + card_height + scale(_dpi, 8.0);
	const int content_bottom = std::max(content_top, static_cast<int>(_layout.bar_y) - scale(_dpi, 4.0));
	const int pie_width = std::max(scale(_dpi, 180.0), content_width * 28 / 100);
	const int gap = scale(_dpi, 8.0);
	const int graph_width = std::max(0, content_width - pie_width - gap);
	const dashboard_rect pie_panel{edge, content_top, edge + pie_width, content_bottom};
	const dashboard_rect graph_panel{edge + pie_width + gap, content_top, edge + pie_width + gap + graph_width,
	                                 content_bottom};
	fill_rounded(draw, pie_panel, SurfaceColor, scale(_dpi, 6.0));
	fill_rounded(draw, graph_panel, SurfaceColor, scale(_dpi, 6.0));
	draw_pie(draw, pie_panel);
	draw_graph(draw, graph_panel);

	const dashboard_rect slider = _layout.slider;
	const dashboard_rect edit = _layout.edit;
	draw_text_box(draw, "Break interval (min):", label_font,
	              {edge, slider.top, static_cast<int>(_layout.label_width) + edge, slider.bottom}, DimTextColor, false,
	              false, true);
	const auto micro = std::format("{} micro-pause{}", today.micro_pauses, today.micro_pauses == 1 ? "" : "s");
	draw_text_box(draw, micro, label_font,
	              {edit.right + scale(_dpi, 12.0), slider.top, edit.right + scale(_dpi, 150.0), slider.bottom},
	              DimTextColor, false, false, true);
	draw_text_box(draw, "ergo-active - break reminder", caption_font,
	              {edge, static_cast<int>(_layout.bar_y), edge + content_width,
	               static_cast<int>(_layout.bar_y + _layout.bar_height)},
	              blend(DimTextColor, BackgroundColor, 0.3f), false, true, true);
}

// A panel's heading, at its top left.
template <class Services>
inline void main_frame<Services>::draw_heading(render::draw_context& draw, const dashboard_rect& panel,
                                               std::string_view text)
{
	const int pad = scale(_dpi, 8.0);
	draw_text_box(draw, text, font(CaptionTextSize, SemiBold),
	              {panel.left + pad, panel.top + pad, panel.right - pad, panel.top + pad + scale(_dpi, 18.0)},
	              DimTextColor, false, false, true);
}

// A legend's coloured square: hollow for what is not there.
template <class Services>
inline void main_frame<Services>::draw_swatch(render::draw_context& draw, const core::recti square,
                                              const core::color32 color, const bool hollow) const
{
	if (!hollow)
	{
		draw.draw_rect(square, core::color(color));
		return;
	}
	const int line = std::max(1, scale(_dpi, 1.0));
	const auto edge = core::color(blend(DimTextColor, SurfaceColor, 0.4f));
	draw.draw_rect({square.left, square.top, square.right, square.top + line}, edge);
	draw.draw_rect({square.left, square.bottom - line, square.right, square.bottom}, edge);
	draw.draw_rect({square.left, square.top, square.left + line, square.bottom}, edge);
	draw.draw_rect({square.right - line, square.top, square.right, square.bottom}, edge);
}

template <class Services>
inline void main_frame<Services>::draw_graph(render::draw_context& draw, const dashboard_rect& panel)
{
	const int pad = scale(_dpi, 8.0);
	const int heading = scale(_dpi, 18.0);
	const int axis = scale(_dpi, 16.0);
	const auto caption_font = font(CaptionTextSize);
	draw_heading(draw, panel, "Last 4 hours");

	// The legend, right-aligned on the heading's line.
	const std::pair<std::string_view, core::color32> legend[] = {{"Keyboard", AccentColor},
	                                                             {"Mouse", ChartMouseColor},
	                                                             {"Break", BreakBandColor}};
	const int swatch = scale(_dpi, 8.0);
	int legend_x = panel.right - pad;
	for (auto entry = std::rbegin(legend); entry != std::rend(legend); ++entry)
	{
		const int text_width = draw.measure_text(entry->first, caption_font, render::text_style::single_line,
		                                         std::numeric_limits<int>::max())
		                           .cx;
		legend_x -= text_width;
		draw_text_box(draw, entry->first, caption_font,
		              {legend_x, panel.top + pad, legend_x + text_width, panel.top + pad + heading}, DimTextColor,
		              false, false, true);
		legend_x -= swatch + scale(_dpi, 4.0);
		const int swatch_y = panel.top + pad + (heading - swatch) / 2;
		draw_swatch(draw, {legend_x, swatch_y, legend_x + swatch, swatch_y + swatch}, entry->second, false);
		legend_x -= scale(_dpi, 12.0);
	}

	const dashboard_rect rect{panel.left + pad, panel.top + pad + heading + scale(_dpi, 4.0), panel.right - pad,
	                          panel.bottom - pad - axis};
	const int width = rect.width();
	const int height = rect.height();
	if (width <= 0 || height <= 0) return;

	// The plot holds the whole window usage_data keeps - its four hours - however wide it is: each column is the mean
	// of the ticks it covers, the newest on the right, smoothed by two passes of a box filter.
	constexpr int ticks = usage_data::MaxUses;
	const auto* uses = _usage.get_uses();
	const auto* markers = _usage.get_break_markers();
	std::vector<float> column_mouse(width), column_keyboard(width), column_breaks(width);
	for (int i = 0; i < width; ++i)
	{
		const int first = static_cast<int>(static_cast<int64_t>(i) * ticks / width);
		const int last = std::max(first + 1, static_cast<int>(static_cast<int64_t>(i + 1) * ticks / width));
		float sum_mouse = 0.0f, sum_keyboard = 0.0f, sum_break = 0.0f;
		for (int tick = first; tick < last; ++tick)
		{
			sum_mouse += static_cast<float>(uses[tick].mouse);
			sum_keyboard += static_cast<float>(uses[tick].keyboard);
			sum_break += static_cast<float>(markers[tick]);
		}
		const auto count = static_cast<float>(last - first);
		column_mouse[i] = sum_mouse / count;
		column_keyboard[i] = sum_keyboard / count;
		column_breaks[i] = sum_break / count;
	}
	const int smooth_radius = std::clamp(width / 80, 3, 12);
	const auto smooth = [width, smooth_radius](const std::vector<float>& values)
	{
		std::vector<float> result(values.size());
		for (int i = 0; i < width; ++i)
		{
			float sum = 0.0f;
			int count = 0;
			for (int j = std::max(0, i - smooth_radius); j <= std::min(width - 1, i + smooth_radius); ++j)
			{
				sum += values[j];
				++count;
			}
			result[i] = sum / static_cast<float>(count);
		}
		return result;
	};
	const auto mouse = smooth(smooth(column_mouse));
	const auto keyboard = smooth(smooth(column_keyboard));
	const auto breaks = smooth(column_breaks);
	float max_value = 0.001f;
	for (int i = 0; i < width; ++i) max_value = std::max(max_value, mouse[i] + keyboard[i]);

	std::vector<core::color32> pixels(static_cast<size_t>(width) * height, BackgroundColor);
	const auto grid = blend(BackgroundColor, TextColor, 0.08f);
	for (int g = 1; g <= 4; ++g)
	{
		const int y = height - static_cast<int>(height * g / 4.0f);
		if (y >= 0 && y < height) std::fill_n(pixels.data() + static_cast<size_t>(y) * width, width, grid);
	}
	const core::color32 outline = blend(AccentColor, TextColor, 0.3f);
	for (int i = 0; i < width; ++i)
	{
		const int x = width - 1 - i;
		if (breaks[i] > 0.01f)
		{
			const auto band = core::lerp(BackgroundColor, BreakBandColor, std::min(1.0f, breaks[i]));
			for (int y = 0; y < height; ++y) pixels[static_cast<size_t>(y) * width + x] = band;
		}
		const float mouse_value = mouse[i];
		const float keyboard_value = keyboard[i];
		const float total = mouse_value + keyboard_value;
		if (total <= 0.001f) continue;
		const int mouse_height = static_cast<int>(mouse_value * height / max_value);
		const int total_height = static_cast<int>(total * height / max_value);
		for (int dy = 0; dy < mouse_height && dy < height; ++dy)
			pixels[static_cast<size_t>(height - 1 - dy) * width + x] = ChartMouseColor;
		for (int dy = mouse_height; dy < total_height && dy < height; ++dy)
			pixels[static_cast<size_t>(height - 1 - dy) * width + x] = AccentColor;
		const int top = height - total_height;
		for (int dy = 0; dy < 2; ++dy)
			if (top + dy >= 0 && top + dy < height) pixels[static_cast<size_t>(top + dy) * width + x] = outline;
	}
	if (const auto surface = make_surface(width, height, pixels))
		render::draw_surface(draw, surface, to_platform_rect(rect));

	// How long ago each column was, under the plot, with a tick at each mark.
	const auto axis_color = blend(TextColor, SurfaceColor, 0.5f);
	for (const int minutes : {30, 60, 120, 180})
	{
		const int x = rect.right -
		              static_cast<int>(static_cast<int64_t>(minutes) * usage_data::TimerGap * width / ticks);
		const std::string label = minutes >= 60 && minutes % 60 == 0 ? std::format("{}h", minutes / 60)
		                                                             : std::format("{}m", minutes);
		draw.draw_rect({x, rect.bottom, x + std::max(1, scale(_dpi, 1.0)), rect.bottom + scale(_dpi, 3.0)},
		               core::color(axis_color));
		draw_text_box(draw, label, caption_font,
		              {x - scale(_dpi, 20.0), rect.bottom + scale(_dpi, 2.0), x + scale(_dpi, 20.0),
		               rect.bottom + axis},
		              axis_color, true, false, true);
	}
}

template <class Services>
inline void main_frame<Services>::draw_pie(render::draw_context& draw, const dashboard_rect& panel)
{
	const int pad = scale(_dpi, 8.0);
	const int heading = scale(_dpi, 18.0);
	const int row_height = scale(_dpi, 18.0);
	const int legend_height = scale(_dpi, 6.0) + 5 * row_height;
	draw_heading(draw, panel, "Today");
	const int size = std::min(panel.width() - pad * 2, panel.height() - pad * 2 - heading - legend_height);
	if (size <= scale(_dpi, 20.0)) return;
	const auto& today = _daily.today();
	const float segments[] = {
		static_cast<float>(today.keyboard_ticks),
		static_cast<float>(today.mouse_ticks),
		static_cast<float>(today.idle_ticks),
		static_cast<float>(today.locked_ticks),
		static_cast<float>(std::max(0, usage_data::MaxUses - today.keyboard_ticks - today.mouse_ticks -
	                                       today.idle_ticks - today.locked_ticks)),
	};
	const core::color32 colors[] = {AccentColor, ChartMouseColor, GreenColor, YellowColor, PieOffColor};
	const int x = panel.left + (panel.width() - size) / 2;
	const int y = panel.top + pad + heading;
	draw_pie_bitmap(draw, {x, y, x + size, y + size}, segments, colors, 5);

	// The legend lines up with the pie's left edge.
	const auto legend_font = font(CaptionTextSize);
	const std::string_view labels[] = {"Keyboard", "Mouse", "Idle", "Locked", "Off"};
	float total = 0.0f;
	for (const float segment : segments) total += segment;
	const int swatch = scale(_dpi, 8.0);
	const int legend_left = x;
	for (int i = 0; i < 5; ++i)
	{
		const int percent = total > 0.0f ? static_cast<int>(segments[i] / total * 100.0f + 0.5f) : 0;
		const int row_y = y + size + scale(_dpi, 6.0) + i * row_height;
		const int swatch_y = row_y + (row_height - swatch) / 2;
		// Off is nothing drawn, so its square is hollow.
		draw_swatch(draw, {legend_left, swatch_y, legend_left + swatch, swatch_y + swatch}, colors[i], i == 4);
		draw_text_box(draw, std::format("{} {}%", labels[i], percent), legend_font,
		              {legend_left + swatch + scale(_dpi, 6.0), row_y, panel.right - pad, row_y + row_height},
		              DimTextColor, false, false, true);
	}
}

template <class Services>
inline void main_frame<Services>::draw_pie_bitmap(render::draw_context& draw, const dashboard_rect& rect,
                                                  const float* segments, const core::color32* colors, const int count)
{
	const int width = rect.width();
	const int height = rect.height();
	const int radius = std::min(width, height) / 2 - 2;
	if (radius < 8) return;
	const int cx = width / 2;
	const int cy = height / 2;
	std::array<core::color32, 64> ring{};
	float total = 0.0f;
	for (int i = 0; i < count; ++i) total += segments[i];
	if (total <= 0.0f) total = 1.0f;
	int slot = 0;
	for (int i = 0; i < count && slot < 64; ++i)
	{
		int slots = static_cast<int>(std::round(segments[i] / total * 64.0f));
		if (i == count - 1) slots = 64 - slot;
		for (int j = 0; j < slots && slot < 64; ++j) ring[slot++] = colors[i];
	}
	if (slot > 0)
		for (; slot < 64; ++slot) ring[slot] = ring[slot - 1];

	const int outer_r1 = (radius - 1) * (radius - 1);
	const int outer_r2 = radius * radius;
	const int outer_diff = std::max(1, outer_r2 - outer_r1);
	const int inner_radius = radius / 2;
	const int inner_r1 = (inner_radius - 1) * (inner_radius - 1);
	const int inner_r2 = inner_radius * inner_radius;
	const int inner_diff = std::max(1, inner_r2 - inner_r1);
	constexpr float dither[4][4] = {
		{1.0f / 64, 9.0f / 64, 3.0f / 64, 11.0f / 64},
		{13.0f / 64, 5.0f / 64, 15.0f / 64, 7.0f / 64},
		{4.0f / 64, 12.0f / 64, 2.0f / 64, 10.0f / 64},
		{16.0f / 64, 8.0f / 64, 14.0f / 64, 6.0f / 64},
	};
	// Clear but for the ring, so the hole and the corners show the panel under it.
	std::vector<core::color32> pixels(static_cast<size_t>(width) * height, core::rgba(0, 0, 0, 0));
	for (int y = 0; y < height; ++y)
	{
		const int dy = y - cy;
		for (int x = 0; x < width; ++x)
		{
			const int dx = x - cx;
			const int distance = dx * dx + dy * dy;
			if (distance < inner_r1 || distance >= outer_r2) continue;
			const double index1 = (std::numbers::pi + std::atan2(static_cast<double>(dy), static_cast<double>(dx))) /
			                      std::numbers::pi * 32.0;
			const double index2 = (std::numbers::pi +
			                       std::atan2(static_cast<double>(dy + 1), static_cast<double>(dx + 1))) /
			                      std::numbers::pi * 32.0;
			const core::color32 c1 = ring[static_cast<int>(index1) % 64];
			const core::color32 c2 = ring[static_cast<int>(index2) % 64];
			core::color32 color = c1 == c2 ? c1
			                               : pixel_lerp(c1, c2,
			                                            static_cast<int>(
															std::clamp(std::abs(index2 - index1), 0.0, 1.0) * 255));
			// The ring is lit towards its rim.
			const float d = (static_cast<float>(distance) / outer_r2 + dither[x % 4][y % 4]) * 0.25f;
			const int lighten = static_cast<int>(d * 40.0f);
			color = core::rgba(std::min(255, static_cast<int>(core::get_r(color)) + lighten),
			                   std::min(255, static_cast<int>(core::get_g(color)) + lighten),
			                   std::min(255, static_cast<int>(core::get_b(color)) + lighten));
			// Its edges fade into what is under it.
			float coverage = 1.0f;
			if (distance > outer_r1) coverage = 1.0f - static_cast<float>(distance - outer_r1) / outer_diff;
			else if (distance < inner_r2) coverage = static_cast<float>(distance - inner_r1) / inner_diff;
			const auto alpha = static_cast<uint32_t>(std::clamp(coverage, 0.0f, 1.0f) * 255.0f + 0.5f);
			pixels[static_cast<size_t>(y) * width + x] = core::rgba(core::get_r(color), core::get_g(color),
			                                                        core::get_b(color), alpha);
		}
	}
	if (const auto surface = make_surface(width, height, pixels, true))
		render::draw_surface(draw, surface, to_platform_rect(rect));
}
