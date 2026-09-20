/* app.c - ergo-active's application: the one static state, the platform's lifecycle and what each command does. The
   reminder policy is the dashboard's; this file applies what it decides to the tray, the window and the system. */

#include "app.h"

#include "chart.h"
#include "dashboard.h"
#include "model.h"
#include "native.h"
#include "services.h"

#include "libdesktop/base.h"
#include "libdesktop/platform.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/instance.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* The single-instance lock, and the signal a second launch sends the first. The system names the lock for the user
   itself, so the name is the application's alone. */
static const char instance_lock_name[] = "ergo-active";
static const char show_window_signal[] = "ergo-active-show-window";

/* The window's placement, kept as the Windows WINDOWPLACEMENT the application always saved: 44 bytes, little-endian. */
static const char placement_name[] = "window_rect";
enum
{
	EA_PLACEMENT_BYTES = 44,
	EA_SW_SHOWNORMAL = 1,
	EA_SW_SHOWMAXIMIZED = 3,
	EA_INSTANCE_TIMEOUT_MS = 2000,
	/* A second launch the first declines, being on its way out or not yet serving, waits this long for its lock. */
	EA_INSTANCE_WAIT_MS = 10000,
	EA_INSTANCE_RETRY_MS = 100
};

/* The gate a second launch's signal passes: closed until the run serves it and once shutdown begins, so a launch is
   never accepted into a loop that will not hand it over; busy while the receiver's thread posts it. */
enum
{
	EA_GATE_CLOSED = 0,
	EA_GATE_OPEN = 1,
	EA_GATE_BUSY = 2
};

static ea_app app;

static const ui_app_def tables = {
	.name = DD_STR("ergo-active"),
	.command_count = EA_COMMAND_COUNT,
	.commands = ea_commands,
	.command_states = app.command_states,
	.menus = ea_menus,
	.menu_count = EA_MENU_COUNT,
	.theme = &ea_theme,
};

static void save_placement(void);

ea_app* ea_app_state(void)
{
	return &app;
}

const ui_app_def* ea_tables(void)
{
	return &tables;
}

static void log_line(const char* message)
{
	sys_log* log = pf_log();
	if (log != NULL)
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("ergo-active"), dd_string_cstr(message));
	}
}

/* Shutdown begins: a second launch is declined from now on. A signal the receiver's thread is posting is let finish
   first, so its post is made while the loop still hands posts over. */
static void close_signal_gate(void)
{
	uint32_t expected = EA_GATE_OPEN;
	while (!sys_atomic_compare_exchange_u32(&app.signal_gate, &expected, EA_GATE_CLOSED))
	{
		if (expected == EA_GATE_CLOSED)
		{
			return;
		}
		sys_cpu_pause();
		expected = EA_GATE_OPEN;
	}
}

/* ---- The tray ------------------------------------------------------------------------------------------------------ */

/* The tray icon: a disc in the urgency's colour with a white check. BGRA8, as the system takes it. */
static void make_tray_icon(uint8_t* out, const int32_t level)
{
	const ea_rgb color = level >= 2   ? ea_colors[EA_COLOR_RED]
	                     : level == 1 ? ea_colors[EA_COLOR_YELLOW]
	                                  : ea_colors[EA_COLOR_GREEN];
	const float half = EA_TRAY_SIZE * 0.5f;
	const float radius = half - 0.5f;
	memset(out, 0, EA_TRAY_SIZE * EA_TRAY_SIZE * 4);
	for (int32_t y = 0; y < EA_TRAY_SIZE; ++y)
	{
		for (int32_t x = 0; x < EA_TRAY_SIZE; ++x)
		{
			const float dx = (float)x + 0.5f - half;
			const float dy = (float)y + 0.5f - half;
			const float distance = sqrtf(dx * dx + dy * dy);
			float coverage;
			uint8_t* p;
			if (distance > radius + 0.7f)
			{
				continue;
			}
			coverage = radius + 0.5f - distance;
			coverage = coverage < 0.0f ? 0.0f : coverage > 1.0f ? 1.0f : coverage;
			p = out + ((size_t)y * EA_TRAY_SIZE + (size_t)x) * 4;
			p[0] = color.b;
			p[1] = color.g;
			p[2] = color.r;
			p[3] = (uint8_t)(coverage * 255.0f);
		}
	}

	/* A small white check keeps the status icon legible without a native icon of its own. */
	for (int32_t i = 0; i < 4; ++i)
	{
		uint8_t* p = out + ((size_t)(9 + i) * EA_TRAY_SIZE + (size_t)(5 + i)) * 4;
		p[0] = 0xFF;
		p[1] = 0xFF;
		p[2] = 0xFF;
		p[3] = 0xFF;
	}
	for (int32_t i = 0; i < 5; ++i)
	{
		uint8_t* p = out + ((size_t)(12 - i) * EA_TRAY_SIZE + (size_t)(8 + i)) * 4;
		p[0] = 0xFF;
		p[1] = 0xFF;
		p[2] = 0xFF;
		p[3] = 0xFF;
	}
}

static pf_tray_desc tray_desc(const dd_string tooltip)
{
	pf_tray_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.icon.pixels = app.tray_pixels;
	desc.icon.stride = EA_TRAY_SIZE * 4;
	desc.icon.width = EA_TRAY_SIZE;
	desc.icon.height = EA_TRAY_SIZE;
	desc.icon.format = DD_PIXEL_BGRA8;
	desc.icon.orientation = DD_ORIENTATION_TOP_LEFT;
	desc.tooltip = tooltip;
	desc.view = &app.dashboard_view.view;
	desc.token = EA_POST_TRAY;
	desc.generation = app.dashboard_view.view.generation;
	return desc;
}

/* Puts the icon on the tray at the urgency and with the status as its tooltip. */
void ea_apply_tray(void)
{
	const int32_t level = app.dashboard.urgency;
	pf_tray_desc desc;
	if (!app.tray_installed)
	{
		return;
	}
	if (level != app.tray_level)
	{
		make_tray_icon(app.tray_pixels, level);
		app.tray_level = level;
	}
	desc = tray_desc(dd_string_cstr(app.dashboard.status));
	(void)pf_tray_set(&desc);
}

static void show_balloon(void)
{
	ea_balloon* balloon = &app.dashboard.balloon;
	if (!balloon->pending)
	{
		return;
	}
	balloon->pending = false;
	if (app.tray_installed)
	{
		(void)pf_tray_balloon(dd_string_cstr(balloon->title), dd_string_cstr(balloon->text), PF_BALLOON_INFO);
	}
}

/* The commands' states: Hide to tray is there only where there is a tray to hide in. */
void ea_update_commands(void)
{
	ui_window* w = app.window_open ? pf_window_ui(EA_WINDOW) : NULL;
	app.command_states[EA_CMD_HIDE - 1] = app.tray_installed ? 0 : (uint8_t)UI_COMMAND_HIDDEN;
	app.command_states[EA_CMD_EXIT - 1] = 0;
	app.command_states[EA_CMD_RESTORE - 1] = 0;
	if (app.dashboard_view.view.def != NULL)
	{
		ui_show(&app.dashboard_view.view, EA_ID_HIDE, app.tray_installed);
	}
	if (w != NULL)
	{
		ui_commands_changed(w);
	}
}

/* ---- The window ---------------------------------------------------------------------------------------------------- */

void ea_show_window(void)
{
	if (!app.window_open)
	{
		return;
	}
	(void)pf_window_command(EA_WINDOW, PF_CMD_SHOW);
	(void)pf_window_command(EA_WINDOW, PF_CMD_ACTIVATE);
	ea_views_sync();
}

void ea_hide_window(void)
{
	if (app.window_open && app.tray_installed)
	{
		(void)pf_window_command(EA_WINDOW, PF_CMD_HIDE);
	}
}

/* An explicit exit stops the run while the window is still available to save its placement. */
void ea_request_exit(void)
{
	if (app.window_open)
	{
		close_signal_gate();
		pf_quit(0);
	}
}

/* The user asked for the window to close. With a tray the question says whether to hide or exit; without one, or when
   the session ends, the window closes. */
bool ea_close_requested(void)
{
	const ea_close decision = ea_close_decision(app.session_ending, app.tray_installed);
	if (decision == EA_CLOSE_ASK)
	{
		ea_ask_close();
		return false;
	}
	/* The platform reaps a natively closed window before the app's stop callback. */
	close_signal_gate();
	if (!app.agent_session)
	{
		save_placement();
	}
	return true;
}

/* The tray's payload: a uint32_t event, then for its menu the screen point and whether the keyboard asked. */
void ea_tray_heard(const dd_view_u8 payload)
{
	dd_reader reader = dd_reader_make(payload);
	const uint32_t event = dd_read_u32le(&reader);
	pf_window_info info;
	int32_t x;
	int32_t y;
	if (event == (uint32_t)PF_TRAY_ACTIVATE || event == (uint32_t)PF_TRAY_BALLOON)
	{
		ea_show_window();
		return;
	}
	if (event != (uint32_t)PF_TRAY_MENU || !app.window_open)
	{
		return;
	}
	x = (int32_t)dd_read_u32le(&reader);
	y = (int32_t)dd_read_u32le(&reader);
	memset(&info, 0, sizeof info);
	if (pf_window_get(EA_WINDOW, &info) != DD_OK)
	{
		return;
	}
	/* The menu of Restore and Exit opens from the window's view, which a hidden window cannot show: it is shown first.
	   NEEDS ui: dd_status ui_menu_show_at_screen(ui_view* view, uint32_t menu, uint32_t id, uint64_t item,
	   ld_point screen_pixels) - a context menu at a point on the screen, outside the window, as a tray's is. */
	if (!info.visible || info.minimised)
	{
		ea_show_window();
		memset(&info, 0, sizeof info);
		if (pf_window_get(EA_WINDOW, &info) != DD_OK)
		{
			return;
		}
	}
	{
		const int32_t border = (info.bounds.right - info.bounds.left - info.size.width) / 2;
		const int32_t client_left = info.bounds.left + (border > 0 ? border : 0);
		const int32_t client_top = info.bounds.bottom - (border > 0 ? border : 0) - info.size.height;
		const double scale = info.scale > 0.0 ? info.scale : 1.0;
		ld_pointf at;
		at.x = (float)((double)(x - client_left) / scale);
		at.y = (float)((double)(y - client_top) / scale);
		(void)ui_menu_show(&app.dashboard_view.view, EA_MENU_TRAY, 0, 0, at);
	}
}

/* A periodic save's outcome, on the loop's thread: the dashboard applies it while it is the latest save made. */
void ea_saved_heard(const dd_view_u8 payload)
{
	ea_save_block block;
	if (payload.len != sizeof block ||
	    dd_block_check(payload, (uint32_t)EA_SAVE_MAGIC, (uint32_t)EA_SAVE_VERSION) == NULL)
	{
		return;
	}
	memcpy(&block, payload.p, sizeof block);
	ea_dashboard_saved(&app.dashboard, &block.outcome);
}

/* Where the window was, as the Windows placement the application always saved. */
static void save_placement(void)
{
	pf_window_info info;
	uint8_t bytes[EA_PLACEMENT_BYTES];
	ld_rect bounds;
	dd_writer writer;
	memset(&info, 0, sizeof info);
	if (pf_window_get(EA_WINDOW, &info) != DD_OK)
	{
		return;
	}
	bounds = info.placement.valid ? info.placement.bounds : info.bounds;
	memset(bytes, 0, sizeof bytes);
	writer = dd_writer_make(dd_slice_u8_make(bytes, sizeof bytes));
	dd_write_u32le(&writer, EA_PLACEMENT_BYTES); /* length */
	dd_write_u32le(&writer, 0);                  /* flags */
	dd_write_u32le(&writer,
	               (uint32_t)(info.placement.maximised || info.maximised ? EA_SW_SHOWMAXIMIZED : EA_SW_SHOWNORMAL));
	for (int32_t i = 0; i < 4; ++i)
	{
		dd_write_u32le(&writer, UINT32_MAX); /* the minimised and maximised corners: -1, -1 */
	}
	dd_write_u32le(&writer, (uint32_t)bounds.left);
	dd_write_u32le(&writer, (uint32_t)bounds.top);
	dd_write_u32le(&writer, (uint32_t)bounds.right);
	dd_write_u32le(&writer, (uint32_t)bounds.bottom);
	(void)sys_settings_set_bytes(pf_settings(), dd_string_cstr(""), dd_string_cstr(placement_name),
	                             dd_view_u8_make(bytes, sizeof bytes));
}

/* The placement a previous run saved, if it is there and names a place: where the window opens. */
static bool saved_placement(pf_placement* out)
{
	uint8_t bytes[EA_PLACEMENT_BYTES];
	dd_view_u8 value = {NULL, 0};
	size_t needed = 0;
	dd_reader reader;
	uint32_t show;
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
	const dd_status status = sys_settings_get_bytes(pf_settings(), dd_string_cstr(""), dd_string_cstr(placement_name),
	                                                dd_slice_u8_make(bytes, sizeof bytes), &value, &needed);
	if (status != DD_OK || value.len != EA_PLACEMENT_BYTES)
	{
		return false;
	}
	reader = dd_reader_make(value);
	(void)dd_read_u32le(&reader);
	(void)dd_read_u32le(&reader);
	show = dd_read_u32le(&reader);
	for (int32_t i = 0; i < 4; ++i)
	{
		(void)dd_read_u32le(&reader);
	}
	left = (int32_t)dd_read_u32le(&reader);
	top = (int32_t)dd_read_u32le(&reader);
	right = (int32_t)dd_read_u32le(&reader);
	bottom = (int32_t)dd_read_u32le(&reader);
	if (left == right || top == bottom)
	{
		return false;
	}
	out->bounds.left = left;
	out->bounds.top = top;
	out->bounds.right = right;
	out->bounds.bottom = bottom;
	out->maximised = show == EA_SW_SHOWMAXIMIZED;
	out->valid = true;
	return true;
}

/* ---- The timer and the input --------------------------------------------------------------------------------------- */

/* One timer period: the input and the lock are read only when periods have passed, and the dashboard's policy decides
   what they mean. A save due is handed to the writer; while no writer runs, one it cannot take is made here. */
void ea_period(void)
{
	const uint64_t periods = ea_dashboard_take_periods(&app.dashboard, ea_native_elapsed_ms());
	ea_input_sample input;
	bool locked;
	if (periods == 0)
	{
		return;
	}
	input = ea_native_input_sample();
	locked = ea_native_screen_locked();
	ea_dashboard_apply(&app.dashboard, periods, input, locked);
	app.data_version += 1;
	if (ea_dashboard_save_due(&app.dashboard))
	{
		if (!ea_saver_submit(&app.saver, &app.dashboard, app.dashboard_view.view.generation) &&
		    !ea_saver_running(&app.saver))
		{
			ea_dashboard_flush(&app.dashboard);
		}
		ea_dashboard_save_delay_if_changed(&app.dashboard);
	}

	show_balloon();
	ea_apply_tray();
	if (!app.tray_installed && app.dashboard.status[0] != '\0' && strcmp(app.dashboard.status, app.title) != 0)
	{
		(void)snprintf(app.title, sizeof app.title, "%s", app.dashboard.status);
		if (app.window_open)
		{
			(void)pf_window_set_title(EA_WINDOW, dd_string_cstr(app.title));
		}
	}
	ea_views_sync();
}

/* ---- The lifecycle ------------------------------------------------------------------------------------------------- */

/* A second launch, on the receiver's thread: the window is asked for through the dashboard's view. Declined unless the
   gate is open, so the launch is not told it was taken by a run that is starting or ending. */
static bool receive_signal(void* ctx, dd_view_string args)
{
	(void)ctx;
	(void)args;
	uint32_t expected = EA_GATE_OPEN;
	if (!sys_atomic_compare_exchange_u32(&app.signal_gate, &expected, EA_GATE_BUSY))
	{
		return false;
	}
	const bool posted = pf_post(&app.dashboard_view.view, EA_POST_SHOW, 0, dd_view_u8_make(NULL, 0)) == DD_OK;
	sys_atomic_store_u32(&app.signal_gate, EA_GATE_OPEN);
	return posted;
}

/* Where the writer's outcomes go: to the dashboard's view, which hears them on the loop's thread. */
static dd_status saver_post(void* ctx, const uint64_t generation, const dd_block* block)
{
	(void)ctx;
	return pf_post_block(&app.dashboard_view.view, EA_POST_SAVED, generation, block);
}

static void system_heard(void* ctx, pf_system_event event)
{
	(void)ctx;
	if (event == PF_SYS_SESSION_ENDING)
	{
		app.session_ending = true;
		/* The writer's saves end first, so the save made here is the last one. */
		ea_saver_stop(&app.saver);
		ea_dashboard_flush(&app.dashboard);
	}
}

/* The single-instance lock: false where this run must go no further, a second copy that signalled the first among
   them. A first copy that declines the signal, or does not serve it yet, is starting or ending: the lock is tried
   again for a while, so a launch made as the first exits becomes the instance rather than vanish. */
static bool take_instance(dd_status* status)
{
	dd_error error;
	char message[EA_ERROR_BYTES + 64];
	for (uint32_t waited = 0;; waited += EA_INSTANCE_RETRY_MS)
	{
		bool already_running = false;
		memset(&error, 0, sizeof error);
		*status = sys_instance_lock_acquire(dd_string_cstr(instance_lock_name), &app.instance_lock, &already_running,
		                                    &error);
		if (*status != DD_OK)
		{
			(void)snprintf(message, sizeof message, "could not acquire its instance lock: %s", error.text);
			log_line(message);
			return false;
		}
		if (!already_running)
		{
			app.instance_locked = true;
			return true;
		}

		/* A second copy signals the first and exits before the window is made, with the code a normal run ends with. */
		memset(&error, 0, sizeof error);
		const sys_instance_reply reply = sys_instance_send(dd_string_cstr(show_window_signal),
		                                                   dd_view_string_make(NULL, 0), EA_INSTANCE_TIMEOUT_MS,
		                                                   &app.scratch, &error);
		const bool retry = reply == SYS_INSTANCE_DECLINED || reply == SYS_INSTANCE_NOT_RUNNING;
		if (!retry || waited >= EA_INSTANCE_WAIT_MS)
		{
			if (reply != SYS_INSTANCE_ACCEPTED)
			{
				(void)snprintf(message, sizeof message, "the running copy did not take the launch: %s",
				               reply == SYS_INSTANCE_DECLINED      ? "it declined"
				               : reply == SYS_INSTANCE_NOT_RUNNING ? "it does not answer"
				               : reply == SYS_INSTANCE_TIMED_OUT   ? "it timed out"
				                                                   : error.text);
				log_line(message);
			}
			pf_quit(0);
			return false;
		}
		sys_sleep_ms(EA_INSTANCE_RETRY_MS);
	}
}

static void load_dashboard_icon(void)
{
	ui_picture_state* icon = &app.dashboard_view.app_icon;
	const dd_arena_mark mark = dd_arena_save(&app.scratch);
	dd_pack pack = dd_pack_alloc(sys_heap_allocator());
	const pf_image_block* image = NULL;
	if (pf_image_app_icon(&pack, &app.scratch, &image) == DD_OK && image != NULL && pf_image_success(image))
	{
		const dd_image_view view = pf_image_view(image);
		if (draw_textures_put(pf_textures(), view, &icon->texture) == DD_OK)
		{
			icon->size = (ld_size){view.width, view.height};
		}
	}
	if (image != NULL)
	{
		dd_block_free(&image->header, pack.alloc);
	}
	dd_arena_restore(&app.scratch, mark);
	if (icon->texture.generation == 0)
	{
		log_line("could not load the dashboard icon");
		ui_show(&app.dashboard_view.view, EA_ID_APP_ICON, false);
	}
}

static dd_status open_window(void)
{
	pf_window_desc desc;
	pf_placement placement;
	ui_window* w;
	dd_status status;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("ergo-active");
	desc.size.width = EA_WINDOW_WIDTH;
	desc.size.height = EA_WINDOW_HEIGHT;
	desc.min_size.width = EA_MIN_WIDTH;
	desc.min_size.height = EA_MIN_HEIGHT;
	memset(&placement, 0, sizeof placement);
	if (!app.agent_session && saved_placement(&placement))
	{
		desc.placement = placement;
	}
	status = pf_window_open(EA_WINDOW, &desc);
	if (status != DD_OK)
	{
		log_line("could not create the dashboard window");
		return status;
	}
	app.window_open = true;
	w = pf_window_ui(EA_WINDOW);
	ea_views_init(&app.dashboard_view);
	ea_views_sync();
	status = ea_dashboard_open_view(w);
	if (status == DD_OK)
	{
		load_dashboard_icon();
	}
	return status;
}

/* The run's start. The platform does not call stop for a start that fails, so the wrapper below undoes it. */
static dd_status start_run(const pf_start* info)
{
	char folder_storage[EA_SERVICES_PATH_BYTES];
	dd_string folder;
	dd_status status = DD_OK;
	app.agent_session = info->agent;
	app.tray_level = -1;
	dd_arena_init_growable(&app.scratch, sys_heap_allocator(), 0);
	dd_arena_init_growable(&app.agent_arena, sys_heap_allocator(), 0);
	app.arenas_ready = true;

	if (!app.agent_session && !take_instance(&status))
	{
		return status;
	}

	folder = ea_services_data_folder(info->args, dd_slice_u8_make((uint8_t*)folder_storage, sizeof folder_storage));
	ea_services_open(&app.services, folder, !app.agent_session);
	if (!app.services.ready)
	{
		char message[EA_ERROR_BYTES + 64];
		(void)snprintf(message, sizeof message, "activity persistence unavailable: %s", app.services.diagnostic);
		log_line(message);
	}
	ea_dashboard_open(&app.dashboard, &app.services.host, true, &app.scratch);

	/* A break reminder never keeps the display awake. Holding the screen saver off also resets the idle time an X server
	   reports, which is how Linux learns of activity, so this comes before it is read. */
	(void)pf_keep_awake(false);
	app.dashboard.activity_known = ea_native_input_open();
	if (!app.dashboard.activity_known)
	{
		log_line("keyboard and mouse activity could not be determined at startup");
	}
	/* The timer's periods count from here, before the window opens and arms the timer, so its first period is whole. */
	ea_dashboard_attach(&app.dashboard, ea_native_elapsed_ms());

	status = open_window();
	if (status != DD_OK)
	{
		return status;
	}

	/* The tray is the system's where the platform has one; an agent session shows none. */
	if (!app.agent_session && ea_native_tray_supported() && (pf_capabilities() & PF_CAP_TRAY) != 0)
	{
		pf_tray_desc tray;
		make_tray_icon(app.tray_pixels, 0);
		app.tray_level = 0;
		tray = tray_desc(dd_string_cstr("ergo-active"));
		app.tray_installed = pf_tray_set(&tray) == DD_OK;
		if (!app.tray_installed)
		{
			log_line("tray service unavailable: the system tray is not available");
		}
	}
	ea_dashboard_set_tray(&app.dashboard, app.tray_installed);
	ea_update_commands();
	ea_views_sync();

	/* The writer saves on its own thread, from the window's view onwards. An agent session saves nothing, so it has none. */
	if (!app.agent_session)
	{
		dd_error error;
		const ea_saver_sink sink = {NULL, saver_post};
		memset(&error, 0, sizeof error);
		if (!ea_saver_start(&app.saver, &app.services.host, &sink, sys_heap_allocator(), &error))
		{
			char message[EA_ERROR_BYTES + 128];
			(void)snprintf(message, sizeof message,
			               "the background writer could not start, so saves are made on the loop's thread: %s",
			               error.text);
			log_line(message);
		}
	}

	/* The signal is the process's, which keeps it after the application has gone. */
	if (!app.agent_session)
	{
		dd_error error;
		memset(&error, 0, sizeof error);
		sys_atomic_store_u32(&app.signal_gate, EA_GATE_OPEN);
		if (sys_instance_receive(dd_string_cstr(show_window_signal), receive_signal, NULL, sys_heap_allocator(),
		                         &app.receiver, &error) == DD_OK)
		{
			app.receiving = true;
		}
		else
		{
			close_signal_gate();
		}
	}
	(void)pf_system_listen(system_heard, NULL);
	return DD_OK;
}

static void stop(void* ctx)
{
	draw_textures* textures = pf_textures();
	(void)ctx;
	/* A second launch is declined, and no longer heard, before anything else is taken down. */
	close_signal_gate();
	if (app.receiving)
	{
		sys_instance_receiver_stop(&app.receiver);
		app.receiving = false;
	}
	if (!app.agent_session && app.window_open)
	{
		save_placement();
	}
	/* The writer's last save is made before the dashboard's final one, so the final one is the latest on disk. */
	ea_saver_stop(&app.saver);
	if (app.dashboard.host != NULL)
	{
		ea_dashboard_close(&app.dashboard);
	}
	if (app.tray_installed)
	{
		(void)pf_tray_remove();
		app.tray_installed = false;
	}
	if (textures != NULL)
	{
		if (app.dashboard_view.app_icon.texture.generation != 0)
		{
			draw_textures_remove(textures, app.dashboard_view.app_icon.texture);
			memset(&app.dashboard_view.app_icon.texture, 0, sizeof app.dashboard_view.app_icon.texture);
		}
		if (app.graph.texture.generation != 0)
		{
			draw_textures_remove(textures, app.graph.texture);
		}
		if (app.pie.texture.generation != 0)
		{
			draw_textures_remove(textures, app.pie.texture);
		}
	}
	memset(&app.graph, 0, sizeof app.graph);
	memset(&app.pie, 0, sizeof app.pie);
	ea_native_input_close();
	if (app.instance_locked)
	{
		sys_instance_unlock(&app.instance_lock);
		app.instance_locked = false;
	}
	if (app.arenas_ready)
	{
		dd_arena_free(&app.agent_arena);
		dd_arena_free(&app.scratch);
		app.arenas_ready = false;
	}
}

static dd_status start(void* ctx, const pf_start* info)
{
	const dd_status status = start_run(info);
	if (status != DD_OK)
	{
		stop(ctx);
	}
	return status;
}

pf_app ea_pf_app(void)
{
	pf_app table;
	memset(&table, 0, sizeof table);
	table.ctx = &app;
	table.start = start;
	table.stop = stop;
	return table;
}
