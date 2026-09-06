// main.cpp - ergo-active's application: a libdesktop ui::shell around the dashboard.

#include "libdesktop/platform.h"
#include "libdesktop/ui.h"
#include "libdesktop/ui/shell.h"

#include "ui-frame.h"
#include "desktop-services.h"
#ifdef _WIN32
#include "win-services.h"
#elif defined(__APPLE__)
#include "macos-services.h"
#else
#include "linux-services.h"
#endif

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace
{
#ifdef _WIN32
	using platform_input_monitor = win_input_monitor;
#elif defined(__APPLE__)
	using platform_input_monitor = macos_input_monitor;
#else
	using platform_input_monitor = linux_input_monitor;
#endif
	using desktop_dashboard =
		main_frame<dashboard_services<platform_input_monitor, desktop_uptime, desktop_session_state, desktop_settings,
	                                  desktop_clipboard, desktop_tray>>;

	constexpr std::string_view InstanceMutexName = "Local\\ergo-active-single-instance";
	constexpr std::string_view ShowWindowSignal = "ergo-active-show-window";

	// -data:<folder> keeps the history and the activity window in that folder instead of the user's application
	// data: a portable copy, a test, a screenshot of made-up data. Empty where the command line names none.
	core::folder_path data_folder(const std::string_view command_line)
	{
		for (const auto param : core::split(command_line, true))
		{
			for (const std::string_view prefix : {"-data:", "--data:", "/data:"})
			{
				if (param.size() <= prefix.size() || core::icmp(param.substr(0, prefix.size()), prefix) != 0) continue;
				const auto named = param.substr(prefix.size());
				std::error_code error;
				const auto full = std::filesystem::absolute(std::u8string(named.begin(), named.end()), error);
				if (error) return {};
				const auto utf8 = full.lexically_normal().u8string();
				return core::folder_path(std::string(utf8.begin(), utf8.end()));
			}
		}
		return {};
	}

	class ergo_app final : public ui::shell
	{
	public:
		ergo_app() : shell(make_options()) {}

		bool parse_command_line(const std::string_view command_line) override
		{
			const bool console = serve_agent(command_line);
			if (agent()) add_agent_tools(*agent());
			return console;
		}

		bool init(const std::string_view command_line) override
		{
			_session_ending = false;
			// An agent session is a view of the dashboard beside any reminder the user runs: it takes no instance lock,
			// so it neither signals that reminder nor is signalled by it, and it saves nothing and shows no tray icon.
			const bool agent_session = agent() != nullptr;
			if (!agent_session)
			{
				// A second copy signals the first and exits before the shell makes a window.
				auto locked = platform::try_lock_named_instance(InstanceMutexName);
				if (locked.already_running)
				{
					platform::signal_existing_instance(ShowWindowSignal);
					return false;
				}
				if (!locked.lock)
				{
					core::log("ergo-active", "could not acquire its instance lock: " + locked.error);
					platform::quit(1);
					return false;
				}
				_instance_lock = std::move(locked.lock);
			}

			_activity_store.emplace(!agent_session, data_folder(command_line));
			if (!_activity_store->ready())
				core::log("ergo-active", "activity persistence unavailable: " + _activity_store->diagnostics());
			// A break reminder never keeps the display awake. Holding the screen saver off also resets the idle
			// time an X server reports, which is how Linux learns of activity, so this comes before it is read.
			platform::enable_screen_saver(true);
#ifdef _WIN32
			_input.emplace();
#elif defined(__APPLE__)
			_input.emplace();
#else
			const auto x11 = open_x11_activity();
			if (!x11) core::log("ergo-active", "keyboard and mouse activity is unknown: no X11 session reports it");
			_input.emplace(x11);
#endif
			_session.emplace();
			_uptime.emplace();
			_settings_backend.emplace();
			_clipboard.emplace();
			_tray.emplace(!agent_session);
			_made = std::make_unique<desktop_dashboard>(*_activity_store, *_input, *_uptime, *_session,
			                                            *_settings_backend, *_clipboard, *_tray);
			if (shell::init(command_line)) return true;
			core::log("ergo-active", "could not create the dashboard window");
			platform::quit(1);
			return false;
		}

		std::vector<ui::command_ptr> make_menus() override { return _made->menus(); }
		ui::element_ptr make_content() override { return std::move(_made); }

		bool start(std::string_view) override
		{
			dashboard()->attach(window());
			platform::set_frame_delay(
				std::chrono::milliseconds(static_cast<int64_t>(desktop_dashboard::TimerPeriodSeconds * 1000.0)));
			if (agent()) return true;
			// The signal is the process's, which keeps it after the application has gone.
			platform::register_instance_signal(ShowWindowSignal, _scope.guard([this]
			{
				if (auto* const d = dashboard()) d->restore();
			}));
			return true;
		}

		core::mcp::server_info agent_info() override
		{
			return {.name = "ergo-active",
			        .version = "1.1.0",
			        .instructions =
			            "ergo-active's break-reminder dashboard: today's activity, breaks and score, 30-day history "
			            "and the last four hours of keyboard and mouse use. Use activity_summary for today's "
			            "breakdown and 4-hour timeline, activity_history for multi-day trends, and "
			            "break_interval_set (20..120 minutes) to adjust the reminder interval. A session reads the "
			            "user's history (or -data:<folder>) without taking the instance lock, saves nothing and "
			            "shows no tray icon."};
		}

		std::vector<std::pair<std::string, std::string>> agent_help() override
		{
			return {
				{"overview",
			     "Using ergo-active over MCP:\n"
			     "- activity_summary returns today's score, active/keyboard/mouse/idle/locked minutes, break "
			     "urgency, next break countdown and bucketed 4-hour activity timeline.\n"
			     "- activity_history returns up to 30 days of daily records from history.csv plus period averages.\n"
			     "- break_interval_set sets the break reminder interval in minutes (20..120, kept in memory during "
			     "the session; requires write).\n"
			     "- ui_state reports live dashboard cards and break interval; screenshot captures the dashboard.\n"
			     "- Pass -data:<folder> on the command line to inspect a specific or synthetic history folder."},
			};
		}

		void add_agent_tools(ui::agent_host& host)
		{
			{
				core::mcp::tool t;
				t.name = "activity_summary";
				t.title = "Read today's activity and 4-hour timeline";
				t.description =
					"Returns today's ergonomic score, active/keyboard/mouse/idle/locked minutes, break count, "
					"longest stretch, micro-pauses, next-break countdown, urgency and the rolling 4-hour timeline "
					"aggregated into buckets (default 15 minutes).";
				t.input_schema =
					R"json({"type":"object","properties":{"bucket_minutes":{"type":"integer","minimum":5,"maximum":60,"description":"Minutes per timeline bucket across the 4-hour window (default 15)"}},"additionalProperties":false})json";
				t.annotations.read_only = true;
				t.handler = [this](const core::mcp::call_ptr& call)
				{
					const auto* const d = dashboard();
					if (!d) return call->finish(core::mcp::tool_result::error("Dashboard is not ready."));
					const int bucket = static_cast<int>(call->number("bucket_minutes").value_or(15));
					core::json::writer json;
					json.object();
					auto text = d->agent_summary(json, bucket);
					json.end_object();
					call->finish(core::mcp::structured_result(std::move(text), json.str()));
				};
				host.add(std::move(t), ui::agent_tier::read, true);
			}

			{
				core::mcp::tool t;
				t.name = "activity_history";
				t.title = "Read multi-day activity history";
				t.description =
					"Returns up to 30 days of stored daily records (date, score, active/keyboard/mouse/idle/locked "
					"minutes, breaks, longest stretch, micro-pauses) plus period averages.";
				t.input_schema =
					R"json({"type":"object","properties":{"days":{"type":"integer","minimum":1,"maximum":30,"description":"Maximum recent days to return (default 30)"}},"additionalProperties":false})json";
				t.annotations.read_only = true;
				t.annotations.idempotent = true;
				t.handler = [this](const core::mcp::call_ptr& call)
				{
					const auto* const d = dashboard();
					if (!d) return call->finish(core::mcp::tool_result::error("Dashboard is not ready."));
					const int days = static_cast<int>(call->number("days").value_or(30));
					core::json::writer json;
					json.object();
					auto text = d->agent_history(json, days);
					json.end_object();
					call->finish(core::mcp::structured_result(std::move(text), json.str()));
				};
				host.add(std::move(t), ui::agent_tier::read, true);
			}

			{
				core::mcp::tool t;
				t.name = "break_interval_set";
				t.title = "Set break reminder interval";
				t.description =
					"Sets the dashboard's break reminder interval in minutes (clamped to 20..120), syncing both "
					"the slider and numeric box. Kept in memory for the agent session without modifying the user's "
					"saved settings.";
				t.input_schema =
					R"json({"type":"object","properties":{"minutes":{"type":"integer","minimum":20,"maximum":120,"description":"Break interval in minutes (20..120)"}},"required":["minutes"],"additionalProperties":false})json";
				t.handler = [this](const core::mcp::call_ptr& call)
				{
					auto* const d = dashboard();
					if (!d) return call->finish(core::mcp::tool_result::error("Dashboard is not ready."));
					const int applied = d->set_break_interval(static_cast<int>(*call->number("minutes")));
					core::json::writer json;
					json.object();
					auto text = d->agent_view(json);
					json.end_object();
					call->finish(
						core::mcp::structured_result(std::format("Break interval set to {} minutes. {}", applied, text),
					                                 json.str()));
				};
				host.add(std::move(t), ui::agent_tier::write, true);
			}
		}

		std::vector<ui::agent_command> agent_commands() override
		{
			auto commands = shell::agent_commands();
			for (auto& c : commands)
			{
				if (c.name != "file_exit") continue;
				// Exit stays the watching user's way to close the window.
				c.need = ui::agent_tier::refused;
				c.why = "ends the session: close the session's input instead";
				c.user_may_run = true;
			}
			return commands;
		}

		std::string agent_view(core::json::writer& json, size_t) override
		{
			const auto* const d = dashboard();
			return d ? d->agent_view(json) : std::string{};
		}

		bool agent_describe(const ui::element& e, ui::agent_element& description) override
		{
			const auto* const d = dashboard();
			return d && d->agent_describe(e, description);
		}

		void frame_tick() override
		{
			if (auto* const d = dashboard()) d->on_timer();
		}

		void system_event(const platform::os_event_type event) override
		{
			if (event == platform::os_event_type::session_ending)
			{
				_session_ending = true;
				if (auto* const d = dashboard()) d->mark_session_ending();
			}
		}

		bool can_exit() override
		{
			auto* const d = dashboard();
			if (_session_ending || (d && d->take_skip_close_prompt())) return shell::can_exit();
			// With no tray to hide in, closing the dashboard ends the reminder.
			if (d && !d->tray_available()) return shell::can_exit();
			const auto result = platform::message_box(
				nullptr,
				"When hidden, ergo-active will continue monitoring activity and remind you to take breaks.\n\n"
				"Choose Yes to hide, No to exit, or Cancel to keep the dashboard open.",
				"ergo-active", {platform::message_box_buttons::yes_no_cancel, platform::message_box_icon::question});
			if (result == platform::message_box_result::yes)
			{
				if (d) d->hide();
				return false;
			}
			return result == platform::message_box_result::no && shell::can_exit();
		}

		void stop() override
		{
			if (auto* const d = dashboard()) d->flush();
		}

		void final_exit() override
		{
			platform::set_frame_delay(std::chrono::milliseconds(0));
			_session_ending = false;
			// The dashboard goes with the shell's tree, saving through the services before they go.
			shell::final_exit();
			_made.reset();
			_tray.reset();
			_clipboard.reset();
			_settings_backend.reset();
			_session.reset();
			_uptime.reset();
			_input.reset();
			_activity_store.reset();
			_instance_lock.reset();
		}

		ui::focus_mode focus_mode() const override
		{
			const auto* const d = dashboard();
			return d && d->editor_focused() ? ui::focus_mode::text_edit : ui::focus_mode::none;
		}

		bool on_event(const ui::frame_event& event) override
		{
			return ui::dispatch_or(event, [this](const ui::frame_event& e) { return shell::on_event(e); },
			                       [this](const ui::focus_changed_event& e)
			{
				shell::on_event(e);
				if (auto* const d = dashboard()) d->focus_changed(e.has_focus, e.child);
			});
		}

	private:
		static ui::shell_options make_options()
		{
			ui::shell_options options;
			options.client_size = {880, 460};
			options.minimum_client = {700, 420};
			options.colors = render::color_style{core::rgba(0x1A, 0x1A, 0x2E), core::rgba(0xE0, 0xE0, 0xE0),
			                                     core::rgba(0x3A, 0x9B, 0xDC)};
			return options;
		}

		// The dashboard, which is the content the shell holds: null before init has made the window and once
		// final_exit has let it go.
		desktop_dashboard* dashboard() const { return static_cast<desktop_dashboard*>(content()); }

		platform::instance_lock_ptr _instance_lock;
		std::optional<desktop_activity_store> _activity_store;
		std::optional<platform_input_monitor> _input;
		std::optional<desktop_uptime> _uptime;
		std::optional<desktop_session_state> _session;
		std::optional<desktop_settings> _settings_backend;
		std::optional<desktop_clipboard> _clipboard;
		std::optional<desktop_tray> _tray;
		// Made by init, before the window, and handed to the shell as its content.
		std::unique_ptr<desktop_dashboard> _made;
		bool _session_ending = false;
		// What the instance signal, which outlasts the application, calls back through: last, so it goes first.
		platform::ui_scope _scope;
	};
}

int main(int argc, char* argv[])
{
	core::set_app_name("ergo-active");
	ergo_app app;
	return platform::run(app, argc, argv);
}
