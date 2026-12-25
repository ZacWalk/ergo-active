/* dashboard_tests.c - behavioural checks for the dashboard: the reminder and input policy, the break-interval edit and
   slider, the close decision, what a timer period applies to the window and the day, the flush, the data folder, and
   what the dashboard's view shows. Nothing is shown: the view is checked through its block and its callback, and the
   store is in memory. The data folder is the run's own, in the temp folder: main removes it after the last test, and a
   later run removes it where this one was killed. */

#include "app.h"
#include "dashboard.h"
#include "ergo-active_tests.h"
#include "memory_host.h"
#include "model.h"
#include "services.h"

#include "dd.h"
#include "dd_test.h"
#include "libdesktop/base/view.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/ui.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	TEST_PATH_BYTES = 1024
};

static const ea_input_sample idle_known = {.known = true};
static const ea_input_sample typing = {.keyboard = 1, .known = true};
static const ea_input_sample unknown = {.known = false};

static memory_store store;
static ea_host host;

/* A clean store, and the dashboard opened over it with the application's scratch arena, taken from the test's
   allocator; done gives it back. */
static ea_app* open_dashboard(dd_test* t, const bool stored)
{
	ea_app* a = ea_app_state();
	memset(&store, 0, sizeof store);
	host = memory_host(&store);
	dd_arena_init_growable(&a->scratch, t->alloc, 0);
	ea_dashboard_open(&a->dashboard, &host, stored, &a->scratch);
	ea_dashboard_attach(&a->dashboard, 0);
	return a;
}

static void done(ea_app* a)
{
	dd_arena_free(&a->scratch);
}

static void set_tray(ea_app* a, const bool installed)
{
	a->tray_installed = installed;
	ea_dashboard_set_tray(&a->dashboard, installed);
}

/* What the application's timer does for a callback at now_ms: the periods that have passed, each with the input and
   the lock. */
static void timer_at(ea_app* a, const uint64_t now_ms, const ea_input_sample input, const bool locked)
{
	const uint64_t periods = ea_dashboard_take_periods(&a->dashboard, now_ms);
	if (periods > 0)
	{
		ea_dashboard_apply(&a->dashboard, periods, input, locked);
	}
}

static const ea_daily_record* today(const ea_app* a)
{
	return ea_daily_today(&a->dashboard.daily);
}

/* ---- The view, through its block ------------------------------------------------------------------------------ */

/* The dashboard's view written as the window would show it. */
static ea_dashboard_view* shown(ea_app* a)
{
	ea_views_init(&a->dashboard_view);
	ea_update_commands();
	ea_views_sync();
	return &a->dashboard_view;
}

static bool contains(const dd_string text, const char* needle)
{
	const size_t n = strlen(needle);
	for (size_t i = 0; i + n <= text.len; ++i)
	{
		if (memcmp(text.p + i, needle, n) == 0)
		{
			return true;
		}
	}
	return false;
}

static bool contains_c(const char* text, const char* needle)
{
	return contains(dd_string_cstr(text), needle);
}

/* Whether a control of the view shows the text: its literal, or what its buffer holds. */
static bool shows(const ea_dashboard_view* v, const char* text)
{
	for (uint32_t row = 0; row < v->view.count; ++row)
	{
		const ui_def* d = &v->view.def[row];
		if (contains(d->text, text))
		{
			return true;
		}
		if (d->buffer != 0 && contains_c((const char*)v + d->buffer, text))
		{
			return true;
		}
	}
	return false;
}

/* The text of control id's buffer. */
static dd_string text_of(const ea_dashboard_view* v, const uint32_t id)
{
	const ui_def* d = ui_def_find(&v->view, id);
	return d != NULL && d->buffer != 0 ? dd_string_cstr((const char*)v + d->buffer) : dd_string_make(NULL, 0);
}

/* What ui hands the view as the user types into the edit: the edit's buffer holds the text, then the view hears it. */
static void type_into_edit(ea_app* a, const char* text, const uint16_t type)
{
	ea_dashboard_view* v = &a->dashboard_view;
	ui_event e;
	(void)ui_set_text(&v->view, EA_ID_EDIT, dd_string_cstr(text));
	memset(&e, 0, sizeof e);
	e.type = type;
	e.id = EA_ID_EDIT;
	e.in.text = dd_string_cstr(v->edit_text);
	(void)ea_dashboard_heard(a, &v->view, &e, NULL);
}

static void move_slider(ea_app* a, const double value)
{
	ea_dashboard_view* v = &a->dashboard_view;
	ui_event e;
	v->slider.value = value;
	memset(&e, 0, sizeof e);
	e.type = UI_EV_CHANGE;
	e.id = EA_ID_SLIDER;
	e.in.number = value;
	(void)ea_dashboard_heard(a, &v->view, &e, NULL);
}

/* ---- The run's own folder ------------------------------------------------------------------------------------- */

/* The files the tests make lie in a folder of the run's own in the system's temporary folder, ergo-active-test-<time>,
   made when a test first asks for it and removed, with the files in it, after the last test. A run that is killed
   leaves its folder, so making one first removes those that runs left a day ago or more. The folders hold files alone. */
static const char run_prefix[] = "ergo-active-test-";
static const int64_t stale_age = INT64_C(864000000000); /* a day, in sys's 100 ns units */
static uint8_t run_text[TEST_PATH_BYTES];
static dd_string run_folder;

/* name in folder, written NUL-terminated into storage; empty without a folder, or when it does not fit. */
static dd_string path_in(const dd_string folder, const char* name, const dd_slice_u8 storage)
{
	const int n = folder.len != 0 && storage.len != 0
	                  ? snprintf((char*)storage.p, storage.len, "%.*s/%s", (int)folder.len, (const char*)folder.p, name)
	                  : -1;
	return n > 0 && (size_t)n < storage.len ? dd_string_make(storage.p, (size_t)n) : dd_string_make(NULL, 0);
}

/* Removes the files in folder, then the folder: DD_OK when it is gone, as when it was never there. */
static dd_status remove_folder(const dd_string folder)
{
	if (folder.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (;;)
	{
		sys_dir_iter it;
		sys_dir_entry entry;
		uint8_t name[1024];
		uint8_t path[TEST_PATH_BYTES];
		size_t count = 0;
		dd_string file;
		dd_status status;
		memset(&it, 0, sizeof it);
		status = sys_dir_open(folder, &it, NULL);
		if (status == DD_NOT_FOUND)
		{
			return DD_OK;
		}
		if (status != DD_OK)
		{
			return status;
		}
		status = sys_dir_next(&it, (sys_dir_entries){&entry, 1}, dd_slice_u8_make(name, sizeof name), &count, NULL);
		file = status == DD_OK && count == 1
		           ? path_in(folder, (const char*)entry.name.p, dd_slice_u8_make(path, sizeof path))
		           : dd_string_make(NULL, 0);
		sys_dir_close(&it);
		if (status != DD_OK)
		{
			return status;
		}
		if (count == 0)
		{
			return sys_dir_remove(folder, NULL);
		}
		status = file.len != 0 ? sys_path_delete(file, NULL) : DD_TOO_LARGE;
		if (status != DD_OK)
		{
			return status;
		}
	}
}

/* Removes the folders of runs a day old or more that were killed before they could remove their own. */
static void remove_stale_runs(const dd_string temp)
{
	const int64_t now = sys_utc_now();
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	if (sys_dir_open(temp, &it, NULL) != DD_OK)
	{
		return;
	}
	for (;;)
	{
		sys_dir_entry entry;
		uint8_t name[1024];
		uint8_t path[TEST_PATH_BYTES];
		size_t count = 0;
		if (sys_dir_next(&it, (sys_dir_entries){&entry, 1}, dd_slice_u8_make(name, sizeof name), &count, NULL) !=
		        DD_OK ||
		    count == 0)
		{
			break;
		}
		if (entry.info.kind == SYS_KIND_DIRECTORY && entry.name.len > sizeof run_prefix - 1 &&
		    memcmp(entry.name.p, run_prefix, sizeof run_prefix - 1) == 0 && entry.info.modified != SYS_TIME_UNSET &&
		    now - entry.info.modified >= stale_age)
		{
			const dd_string stale = path_in(temp, (const char*)entry.name.p, dd_slice_u8_make(path, sizeof path));
			/* A folder that cannot go now is left for a later run. */
			if (stale.len != 0)
			{
				(void)remove_folder(stale);
			}
		}
	}
	sys_dir_close(&it);
}

/* The run's folder, made when a test first asks for it; empty, with the test failed, when it cannot be made. */
static dd_string test_folder(dd_test* t)
{
	uint8_t temp_text[TEST_PATH_BYTES];
	char leaf[64];
	dd_string temp = {NULL, 0};
	if (run_folder.len != 0)
	{
		return run_folder;
	}
	if (!DD_EXPECT_OK(t, sys_folder_path(SYS_FOLDER_TEMP, dd_slice_u8_make(temp_text, sizeof temp_text), &temp, NULL)))
	{
		return run_folder;
	}
	remove_stale_runs(temp);
	(void)snprintf(leaf, sizeof leaf, "%s%" PRId64, run_prefix, sys_utc_now());
	run_folder = path_in(temp, leaf, dd_slice_u8_make(run_text, sizeof run_text));
	if (!DD_EXPECT(t, run_folder.len != 0) || !DD_EXPECT_OK(t, sys_dir_create(run_folder, NULL)))
	{
		run_folder = dd_string_make(NULL, 0);
	}
	return run_folder;
}

bool ea_dashboard_tests_end(void)
{
	const bool removed = run_folder.len == 0 || remove_folder(run_folder) == DD_OK;
	if (!removed)
	{
		(void)printf("the run's folder %.*s could not be removed\n", (int)run_folder.len, (const char*)run_folder.p);
	}
	run_folder = dd_string_make(NULL, 0);
	return removed;
}

/* ---- Checks --------------------------------------------------------------------------------------------------- */

/* The controls' widths in dips, which ui scales by the monitor's; and the pie and the graph split the content 28 to 72,
   the pie never under 180 dips. */
static void test_layout(dd_test* t)
{
	ea_app* a = open_dashboard(t, false);
	const ea_dashboard_view* v = shown(a);
	const ui_def* icon = ui_def_find(&v->view, EA_ID_APP_ICON);
	const ui_def* slider = ui_def_find(&v->view, EA_ID_SLIDER);
	const ui_def* edit = ui_def_find(&v->view, EA_ID_EDIT);
	const ui_def* pie = NULL;
	const ui_def* graph = NULL;
	if (DD_EXPECT(t, icon != NULL && icon->kind == UI_PICTURE))
	{
		DD_EXPECT_EQ_I64(t, 96, icon->width);
		DD_EXPECT_EQ_I64(t, 96, icon->height);
	}
	DD_EXPECT(t, slider != NULL && edit != NULL);
	if (slider != NULL && edit != NULL)
	{
		DD_EXPECT(t, slider->grow > 0);
		DD_EXPECT_EQ_I64(t, 48, edit->width);
	}
	for (uint32_t row = 0; row < v->view.count; ++row)
	{
		const ui_def* d = &v->view.def[row];
		if (d->grow == 28)
		{
			pie = d;
		}
		else if (d->grow == 72)
		{
			graph = d;
		}
	}
	DD_EXPECT(t, pie != NULL && graph != NULL && pie + 1 < graph);
	if (pie != NULL)
	{
		DD_EXPECT_EQ_I64(t, 180, pie->min_width);
		DD_EXPECT_EQ_U64(t, UI_ALIGN_STRETCH, pie->align & UI_ALIGN_MASK);
	}
	if (graph != NULL)
	{
		DD_EXPECT_EQ_U64(t, UI_ALIGN_STRETCH, graph->align & UI_ALIGN_MASK);
	}
	done(a);
}

static void test_window_actions(dd_test* t)
{
	ea_app* a = open_dashboard(t, false);
	set_tray(a, true);
	const ea_dashboard_view* v = shown(a);
	const ui_def* hide = ui_def_find(&v->view, EA_ID_HIDE);
	const ui_def* exit = ui_def_find(&v->view, EA_ID_EXIT);
	DD_EXPECT(t, hide != NULL && hide->kind == UI_BUTTON && hide->command == EA_CMD_HIDE);
	DD_EXPECT(t, exit != NULL && exit->kind == UI_BUTTON && exit->command == EA_CMD_EXIT);
	for (uint32_t row = 0; row < v->view.count; ++row)
	{
		DD_EXPECT(t, v->view.def[row].kind != UI_MENU_BAR);
	}
	DD_EXPECT_EQ_U64(t, 0, ea_tables()->menu_bar);
	DD_EXPECT(t, (v->hide.control.flags & UI_HIDDEN) == 0);

	set_tray(a, false);
	ea_update_commands();
	DD_EXPECT(t, (v->hide.control.flags & UI_HIDDEN) != 0);
	DD_EXPECT(t, (ea_tables()->command_states[EA_CMD_HIDE - 1] & UI_COMMAND_HIDDEN) != 0);
	DD_EXPECT(t, (v->exit.control.flags & UI_HIDDEN) == 0);
	done(a);
}

static void test_delay_editor(dd_test* t)
{
	ea_delay delay;
	char long_text[80];
	ea_delay_init(&delay, EA_MIN_DELAY, EA_MAX_DELAY, 50);
	DD_EXPECT_EQ_I64(t, 50, delay.value);
	DD_EXPECT(t, strcmp(delay.text, "50") == 0);

	/* typed values clamp without destroying the text in progress; leaving the editor commits the clamped value */
	ea_delay_text_changed(&delay, dd_string_cstr("1"));
	DD_EXPECT_EQ_I64(t, 20, delay.value);
	DD_EXPECT(t, strcmp(delay.text, "1") == 0);
	ea_delay_commit(&delay);
	DD_EXPECT(t, strcmp(delay.text, "20") == 0);

	/* the slider's moves clamp at both ends */
	ea_delay_nudge(&delay, 200);
	DD_EXPECT_EQ_I64(t, 120, delay.value);
	DD_EXPECT(t, strcmp(delay.text, "120") == 0);
	ea_delay_nudge(&delay, -200);
	DD_EXPECT_EQ_I64(t, 20, delay.value);
	DD_EXPECT(t, strcmp(delay.text, "20") == 0);

	/* text that is not a number takes the minimum */
	ea_delay_text_changed(&delay, dd_string_cstr("not a number"));
	DD_EXPECT_EQ_I64(t, 20, delay.value);

	/* a text longer than the box is kept in bounds, and a number that does not fit is the minimum */
	memset(long_text, '9', sizeof long_text);
	ea_delay_text_changed(&delay, dd_string_make((const uint8_t*)long_text, sizeof long_text));
	DD_EXPECT_EQ_I64(t, 20, delay.value);
	DD_EXPECT(t, delay.text_len < sizeof delay.text);
}

static void test_event_and_reminder_policy(dd_test* t)
{
	/* cursor movement is the mouse; changed input without it is the keyboard; a locked session and a failed cursor
	   query are neither */
	DD_EXPECT_EQ_I64(t, 1, ea_classify_input(true, true, true, false).mouse);
	DD_EXPECT_EQ_I64(t, 1, ea_classify_input(true, false, true, false).keyboard);
	DD_EXPECT_EQ_I64(t, 0, ea_classify_input(true, true, true, true).mouse);
	DD_EXPECT_EQ_I64(t, 0, ea_classify_input(true, true, false, false).keyboard);
	/* a late timer reports the periods it missed, and an early one ages nothing */
	DD_EXPECT_EQ_I64(t, 2, (int64_t)ea_elapsed_periods(30.0, 10.0, 10.0));
	DD_EXPECT_EQ_I64(t, 0, (int64_t)ea_elapsed_periods(10.0, 10.0, 10.0));
	/* throttling suppresses a reminder; an overdue break wins over the eyes, which come before it is due */
	DD_EXPECT(t, ea_choose_reminder(false, 100, 50, true) == EA_REMINDER_NONE);
	DD_EXPECT(t, ea_choose_reminder(true, 51, 50, true) == EA_REMINDER_BREAK_WARNING);
	DD_EXPECT(t, ea_choose_reminder(true, 40, 50, true) == EA_REMINDER_EYE_STRAIN);
	/* the tray's urgency follows the interval */
	DD_EXPECT_EQ_I64(t, 0, ea_urgency_level(0, 50));
	DD_EXPECT_EQ_I64(t, 1, ea_urgency_level(38, 50));
	DD_EXPECT_EQ_I64(t, 2, ea_urgency_level(50, 50));
}

static void test_ui_render_and_edit_model(dd_test* t)
{
	ea_app* a = open_dashboard(t, false);
	const ea_dashboard_view* v;
	set_tray(a, true);
	v = shown(a);
	/* the title and the cards; the graph's legend for its keyboard, mouse and break colours */
	DD_EXPECT(t, shows(v, "ergo-active"));
	DD_EXPECT(t, shows(v, "ACTIVE TODAY"));
	DD_EXPECT(t, shows(v, "Keyboard") && shows(v, "Mouse") && shows(v, "Break"));
	/* the pie's legend, and the figures it names for a screen reader */
	DD_EXPECT(t, shows(v, "Off 100%"));
	DD_EXPECT(t, contains_c(v->pie_name, "Idle 0%, Locked 0%, Off 100%"));
	/* the break interval's value in its edit box */
	DD_EXPECT_STR(t, "50", text_of(v, EA_ID_EDIT));
	DD_EXPECT_EQ_I64(t, 50, (int64_t)v->slider.value);
	done(a);
}

static void test_sampling_flush_and_session_events(dd_test* t)
{
	ea_app* a = open_dashboard(t, true);
	int32_t writes_before;

	/* a callback before the ten-second period does not sample; the first period does */
	timer_at(a, 9999, typing, false);
	DD_EXPECT_EQ_I64(t, 0, today(a)->keyboard_ticks);
	timer_at(a, 10000, typing, false);
	DD_EXPECT_EQ_I64(t, 1, today(a)->keyboard_ticks);

	/* a locked tick is time away, and uptime that includes a suspend ages the missed periods into a break */
	timer_at(a, 20000, idle_known, true);
	DD_EXPECT_EQ_I64(t, 1, today(a)->locked_ticks);
	timer_at(a, 220000, idle_known, false);
	DD_EXPECT_EQ_I64(t, 1, today(a)->break_count);

	/* the end of a session flushes the usage and the history through the store */
	writes_before = store.file_writes;
	ea_dashboard_flush(&a->dashboard);
	DD_EXPECT(t, store.file_writes > writes_before);
	done(a);
}

/* The dashboard's teardown flushes through the store and saves the break interval. */
static void test_frame_teardown_flushes(dd_test* t)
{
	ea_app* a = open_dashboard(t, true);
	ea_dashboard_close(&a->dashboard);
	DD_EXPECT(t, store.file_writes >= 2);
	DD_EXPECT_EQ_I64(t, 1, store.delay_writes);
	DD_EXPECT_EQ_I64(t, 50, store.delay);
	done(a);
}

/* regression: a store's failure is logged once while it persists, and again after that store has saved, so the log shows
   each outage a user has had rather than only the first. usage.dat is not written while history.csv fails. */
static void test_a_recovered_failure_is_logged_again(dd_test* t)
{
	ea_app* a = open_dashboard(t, true);
	store.fail_writes = true;
	ea_dashboard_flush(&a->dashboard);
	DD_EXPECT_EQ_I64(t, 1, store.log_lines); /* history; usage.dat waits for it */
	ea_dashboard_flush(&a->dashboard);
	DD_EXPECT_EQ_I64(t, 1, store.log_lines);

	store.fail_writes = false;
	ea_dashboard_flush(&a->dashboard);
	store.fail_writes = true;
	ea_dashboard_flush(&a->dashboard);
	DD_EXPECT_EQ_I64(t, 2, store.log_lines);

	/* usage.dat's own failure, after history.csv has saved */
	store.fail_writes = false;
	store.fail_usage = true;
	ea_dashboard_flush(&a->dashboard);
	DD_EXPECT_EQ_I64(t, 3, store.log_lines);
	DD_EXPECT(t, contains_c(store.last_log, "usage"));
	store.fail_usage = false;
	done(a);
}

/* regression: a save that stops after history.csv counts a break neither twice nor not at all. The break the days count
   completed between the two files' saves; on the next start the time since usage.dat was saved is not taken as time away
   again, so the break is not reported a second time. */
static void test_a_torn_save_does_not_count_a_break_twice(dd_test* t)
{
	ea_app* a = open_dashboard(t, true);
	for (int32_t tick = 1; tick <= 5; ++tick)
	{
		timer_at(a, (uint64_t)tick * EA_PERIOD_MS, typing, false);
	}
	for (int32_t tick = 6; tick <= 10; ++tick)
	{
		timer_at(a, (uint64_t)tick * EA_PERIOD_MS, idle_known, false);
	}
	ea_dashboard_flush(&a->dashboard); /* both files: five idle ticks, no break yet */
	for (int32_t tick = 11; tick <= 10 + EA_THREE_MINUTES - 5; ++tick)
	{
		timer_at(a, (uint64_t)tick * EA_PERIOD_MS, idle_known, false);
	}
	DD_EXPECT_EQ_I64(t, 1, today(a)->break_count);
	store.fail_usage = true;
	ea_dashboard_flush(&a->dashboard); /* history.csv holds the break; usage.dat does not follow */
	store.fail_usage = false;

	/* restarted thirty seconds after history.csv, which was saved 130 seconds after usage.dat */
	store.history_age = 30;
	store.usage_age = 30 + 130;
	ea_dashboard_open(&a->dashboard, &host, true, &a->scratch);
	ea_dashboard_attach(&a->dashboard, 0);
	DD_EXPECT_EQ_I64(t, 1, today(a)->break_count);
	/* the window has moved on by the whole time since usage.dat was saved: the last typed tick is sixteen further back */
	DD_EXPECT_EQ_I64(t, 1, a->dashboard.usage.uses[5 + 16].keyboard);
	DD_EXPECT_EQ_I64(t, 0, a->dashboard.usage.uses[4 + 16].keyboard);

	/* a break that did complete while closed, after history.csv was saved, is counted */
	store.history_age = 30 + EA_THREE_MINUTES * EA_SECONDS_PER_TICK;
	store.usage_age = store.history_age + 130;
	ea_dashboard_open(&a->dashboard, &host, true, &a->scratch);
	ea_dashboard_attach(&a->dashboard, 0);
	DD_EXPECT_EQ_I64(t, 2, today(a)->break_count);
	done(a);
}

/* regression: periods a late timer coalesces count toward the next save as much as the periods it sees one by one */
static void test_coalesced_periods_count_toward_a_save(dd_test* t)
{
	ea_app* a = open_dashboard(t, true);
	timer_at(a, EA_PERIOD_MS, typing, false);
	DD_EXPECT_EQ_I64(t, 0, store.file_writes);
	timer_at(a, (uint64_t)EA_FLUSH_TICKS * EA_PERIOD_MS, typing, false);
	DD_EXPECT_EQ_I64(t, 2, store.file_writes);
	DD_EXPECT_EQ_I64(t, 0, a->dashboard.ticks_since_flush);
	done(a);
}

/* regression: today starts at midnight while the input is unknown, as it does while it is reported */
static void test_midnight_rolls_today_without_known_input(dd_test* t)
{
	ea_app* a = ea_app_state();
	memset(&store, 0, sizeof store);
	store.now = memory_default_now + INT64_C(11) * 60 * 60 * 10000000; /* 23:00 */
	host = memory_host(&store);
	dd_arena_init_growable(&a->scratch, t->alloc, 0);
	ea_dashboard_open(&a->dashboard, &host, false, &a->scratch);
	ea_dashboard_attach(&a->dashboard, 0);
	DD_EXPECT(t, strcmp(today(a)->date, "2026-03-04") == 0);

	store.now += INT64_C(2) * 60 * 60 * 10000000; /* 01:00 the next day */
	timer_at(a, EA_PERIOD_MS, unknown, false);
	DD_EXPECT(t, strcmp(today(a)->date, "2026-03-05") == 0);
	DD_EXPECT_EQ_I64(t, 100, today(a)->score);
	done(a);
}

/* regression: today's score is measured against the break interval as soon as it changes, not at the next sample */
static void test_a_new_interval_rescores_today(dd_test* t)
{
	ea_app* a = open_dashboard(t, false);
	set_tray(a, true);
	(void)shown(a);
	for (int32_t tick = 1; tick <= 45 * EA_TICKS_PER_MINUTE; ++tick)
	{
		timer_at(a, (uint64_t)tick * EA_PERIOD_MS, typing, false);
	}
	DD_EXPECT_EQ_I64(t, 100, today(a)->score);

	move_slider(a, 30.0);
	DD_EXPECT_EQ_I64(t, ea_daily_compute_score(today(a), 30), today(a)->score);
	DD_EXPECT(t, today(a)->score < 100);
	DD_EXPECT(t, contains_c(a->dashboard.status, "Break overdue"));

	DD_EXPECT_EQ_I64(t, 60, ea_dashboard_set_break_interval(&a->dashboard, 60));
	DD_EXPECT_EQ_I64(t, 100, today(a)->score);
	done(a);
}

/* regression: a twenty-minute mark a coalesced period passes over is shown, not skipped */
static void test_an_eye_reminder_is_not_skipped(dd_test* t)
{
	ea_app* a = open_dashboard(t, false);
	const int32_t mark = 20 * EA_TICKS_PER_MINUTE;
	set_tray(a, true);
	for (int32_t tick = 1; tick < mark; ++tick)
	{
		timer_at(a, (uint64_t)tick * EA_PERIOD_MS, typing, false);
	}
	DD_EXPECT(t, !a->dashboard.balloon.pending);
	timer_at(a, (uint64_t)(mark + 1) * EA_PERIOD_MS, typing, false);
	DD_EXPECT(t, a->dashboard.balloon.pending);
	DD_EXPECT(t, contains_c(a->dashboard.balloon.title, "20-20-20"));
	DD_EXPECT(t, !ea_usage_should_show_eye_reminder(&a->dashboard.usage));
	done(a);
}

/* Activity the system does not report is neither rest nor a break, and the dashboard says it is unknown. */
static void test_unknown_activity(dd_test* t)
{
	ea_app* a = open_dashboard(t, false);
	const ea_dashboard_view* v;
	set_tray(a, true);
	for (int32_t tick = 1; tick <= EA_THREE_MINUTES + 2; ++tick)
	{
		timer_at(a, (uint64_t)tick * EA_PERIOD_MS, unknown, false);
	}
	DD_EXPECT(t, !a->dashboard.activity_known);
	DD_EXPECT_EQ_I64(t, 0, today(a)->idle_ticks);
	DD_EXPECT_EQ_I64(t, 0, today(a)->break_count);

	v = shown(a);
	DD_EXPECT(t, contains(text_of(v, EA_ID_NOTICE), "does not report keyboard and mouse activity"));
	DD_EXPECT_STR(t, "Unavailable", text_of(v, EA_ID_CARD_VALUE + 1));
	done(a);
}

/* With no tray a close is not asked to hide to one, and an overdue break shows in the window. */
static void test_without_a_tray(dd_test* t)
{
	ea_app* a = open_dashboard(t, false);
	const ea_dashboard_view* v;
	set_tray(a, false);
	DD_EXPECT(t, ea_close_decision(false, a->dashboard.tray_installed) == EA_CLOSE_NOW);

	/* work without a break until one is overdue past the default 50 minute interval */
	for (int32_t tick = 1; tick <= 56 * EA_TICKS_PER_MINUTE; ++tick)
	{
		timer_at(a, (uint64_t)tick * EA_PERIOD_MS, typing, false);
	}
	DD_EXPECT(t, strncmp(a->dashboard.notice, "Take a break!", 13) == 0);

	v = shown(a);
	DD_EXPECT(t, contains(text_of(v, EA_ID_NOTICE), "Take a break!"));

	/* A completed break during sleep clears the reminder even if the first sample on wake is active. */
	timer_at(a, (56 * EA_TICKS_PER_MINUTE + EA_THREE_MINUTES + 1) * (uint64_t)EA_PERIOD_MS, typing, false);
	ea_views_sync();
	DD_EXPECT(t, text_of(v, EA_ID_NOTICE).len == 0);
	DD_EXPECT_STR(t, "50m", text_of(v, EA_ID_CARD_VALUE + 1));
	done(a);
}

static void test_shared_controls_and_policy_state(dd_test* t)
{
	ea_app* a = open_dashboard(t, false);
	const ea_dashboard_view* v;
	set_tray(a, true);
	v = shown(a);

	/* digits typed into the box move the slider and stay as typed */
	type_into_edit(a, "45", UI_EV_CHANGE);
	DD_EXPECT_EQ_I64(t, 45, a->dashboard.delay.value);
	DD_EXPECT_EQ_I64(t, 45, (int64_t)v->slider.value);
	DD_EXPECT_STR(t, "45", text_of(v, EA_ID_EDIT));

	/* what is not a digit is dropped from the box; what is left clamps, and leaving the box shows the clamped value */
	type_into_edit(a, "7x", UI_EV_CHANGE);
	DD_EXPECT_STR(t, "7", text_of(v, EA_ID_EDIT));
	DD_EXPECT_EQ_I64(t, 20, a->dashboard.delay.value);
	type_into_edit(a, "7", UI_EV_COMMIT);
	DD_EXPECT_STR(t, "20", text_of(v, EA_ID_EDIT));

	/* pasting whitespace keeps only the digits */
	type_into_edit(a, "30 ", UI_EV_CHANGE);
	DD_EXPECT(t, strcmp(a->dashboard.delay.text, "30") == 0);
	DD_EXPECT_EQ_I64(t, 30, a->dashboard.delay.value);
	DD_EXPECT_STR(t, "30", text_of(v, EA_ID_EDIT));

	/* the slider writes its value into the box */
	move_slider(a, 33.0);
	DD_EXPECT_EQ_I64(t, 33, a->dashboard.delay.value);
	DD_EXPECT_STR(t, "33", text_of(v, EA_ID_EDIT));

	/* With a tray a user's close asks whether to hide, except at the session's end. */
	DD_EXPECT(t, ea_close_decision(true, true) == EA_CLOSE_NOW);
	DD_EXPECT(t, ea_close_decision(false, true) == EA_CLOSE_ASK);
	DD_EXPECT(t, ea_close_decision(false, false) == EA_CLOSE_NOW);
	done(a);
}

/* regression: what is typed into the box is kept while the scratch arena refuses, which the box's digits never need */
static void test_edit_without_scratch(dd_test* t)
{
	ea_app* a = open_dashboard(t, false);
	const ea_dashboard_view* v;
	set_tray(a, true);
	v = shown(a);
	dd_tally_refuse_nth(&t->tally, 1);
	type_into_edit(a, "4x5", UI_EV_CHANGE);
	dd_tally_refuse_nth(&t->tally, 0);
	DD_EXPECT_STR(t, "45", text_of(v, EA_ID_EDIT));
	DD_EXPECT_EQ_I64(t, 45, a->dashboard.delay.value);
	done(a);
}

/* The folder the command line names: joined to the current folder where the whole path fits; kept as named, which finds
   the same folder, where it would not, as a regression; and none where the command line names none. */
static void test_data_folder_argument(dd_test* t)
{
	static uint8_t long_name[6 + TEST_PATH_BYTES - 2];
	uint8_t current_text[TEST_PATH_BYTES];
	uint8_t storage[TEST_PATH_BYTES];
	char joined[TEST_PATH_BYTES];
	dd_string current = {NULL, 0};
	dd_string args[2] = {dd_string_cstr("ergo-active"), dd_string_cstr("-data:activity")};
	dd_string folder;
	int n;
	if (!DD_EXPECT_OK(t, sys_folder_path(SYS_FOLDER_CURRENT, dd_slice_u8_make(current_text, sizeof current_text),
	                                     &current, NULL)))
	{
		return;
	}
	n = snprintf(joined, sizeof joined, "%.*s/activity", (int)current.len, (const char*)current.p);
	DD_EXPECT(t, n > 0 && (size_t)n < sizeof joined);
	folder = ea_services_data_folder(dd_view_string_make(args, 2), dd_slice_u8_make(storage, sizeof storage));
	DD_EXPECT_STR(t, joined, folder);

	memcpy(long_name, "-data:", 6);
	memset(long_name + 6, 'a', sizeof long_name - 6);
	args[1] = dd_string_make(long_name, sizeof long_name);
	folder = ea_services_data_folder(dd_view_string_make(args, 2), dd_slice_u8_make(storage, sizeof storage));
	DD_EXPECT(t, dd_string_eq(folder, dd_string_make(long_name + 6, sizeof long_name - 6)));

	folder = ea_services_data_folder(dd_view_string_make(args, 1), dd_slice_u8_make(storage, sizeof storage));
	DD_EXPECT_EQ_U64(t, 0, folder.len);
}

/* services' read of history.csv into an arena of its own over alloc: the status, with the arena given back. */
static dd_status read_history(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const ea_services* services = ctx;
	dd_arena arena;
	dd_view_u8 read = {NULL, 0};
	dd_error error;
	dd_status status;
	(void)t;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&arena, alloc, 0);
	status = services->host.read(services->host.ctx, dd_string_cstr("history.csv"), &arena, &read, &error);
	dd_arena_free(&arena);
	return status;
}

/* The data folder: a store given a folder, the run's own, keeps its files there; a read the arena refuses fails, as a
   regression; and a publication that fails says why. */
static void test_data_folder(dd_test* t)
{
	static ea_services services;
	uint8_t file_bytes[TEST_PATH_BYTES];
	const dd_string folder = test_folder(t);
	const dd_string file = path_in(folder, "history.csv", dd_slice_u8_make(file_bytes, sizeof file_bytes));
	dd_error error;
	dd_error failure;
	dd_view_u8 read = {NULL, 0};
	const dd_view_u8 bytes = dd_view_u8_make((const uint8_t*)"date\n", 5);
	sys_file_info info;
	dd_arena arena;
	if (!DD_EXPECT(t, file.len != 0))
	{
		return;
	}
	memset(&error, 0, sizeof error);
	memset(&failure, 0, sizeof failure);
	memset(&info, 0, sizeof info);
	dd_arena_init_growable(&arena, t->alloc, 0);

	/* a store given a folder keeps its files there */
	ea_services_open(&services, folder, true);
	DD_EXPECT(t, services.ready);
	DD_EXPECT_OK(t, services.host.write(services.host.ctx, dd_string_cstr("history.csv"), bytes, &error));
	DD_EXPECT_OK(t, services.host.read(services.host.ctx, dd_string_cstr("history.csv"), &arena, &read, &error));
	DD_EXPECT_BYTES(t, bytes, read);
	DD_EXPECT_OK(t, sys_path_info(file, &info, NULL));
	dd_arena_free(&arena);

	/* regression: a read whose bytes the arena refuses fails, and reads nothing */
	dd_test_refuse_each(t, read_history, &services);

	/* an atomic publication that fails says why */
	sys_test_set_atomic_file_failure(SYS_ATOMIC_TEST_OPEN);
	DD_EXPECT(t, services.host.write(services.host.ctx, dd_string_cstr("history.csv"), bytes, &failure) != DD_OK);
	sys_test_set_atomic_file_failure(SYS_ATOMIC_TEST_NONE);
	DD_EXPECT(t, failure.text[0] != '\0');
}

static void test_label_colors(dd_test* t)
{
	ea_app* a = open_dashboard(t, false);
	ea_dashboard_view* v;
	ui_theme theme;
	ui_label_state* notice;
	ui_label_state* score;
	ui_label_state* next_break;
	ui_label_state* stretch;
	ui_theme_resolve(&ea_theme, &theme);

	/* fresh day: score 100 and full break countdown take success; longest stretch stays the style's own */
	v = shown(a);
	notice = (ui_label_state*)ui_state(&v->view, EA_ID_NOTICE);
	score = (ui_label_state*)ui_state(&v->view, EA_ID_SCORE);
	next_break = (ui_label_state*)ui_state(&v->view, EA_ID_CARD_VALUE + 1);
	stretch = (ui_label_state*)ui_state(&v->view, EA_ID_CARD_VALUE + 3);
	DD_EXPECT(t, notice != NULL && score != NULL && next_break != NULL && stretch != NULL);
	if (notice != NULL && score != NULL && next_break != NULL && stretch != NULL)
	{
		DD_EXPECT_EQ_U64(t, theme.warning, notice->color);
		DD_EXPECT_EQ_U64(t, theme.success, score->color);
		DD_EXPECT_EQ_U64(t, theme.success, next_break->color);
		DD_EXPECT_EQ_U64(t, 0, stretch->color);
	}

	/* approaching and overdue breaks move next break and max stretch through warning to error */
	(void)ea_dashboard_set_break_interval(&a->dashboard, 20);
	for (int32_t tick = 1; tick <= 16 * EA_TICKS_PER_MINUTE; ++tick)
	{
		timer_at(a, (uint64_t)tick * EA_PERIOD_MS, typing, false);
	}
	ea_views_sync();
	if (next_break != NULL && stretch != NULL)
	{
		DD_EXPECT_EQ_U64(t, theme.error, next_break->color);
		DD_EXPECT_EQ_U64(t, theme.warning, stretch->color);
	}

	/* a long continuous stretch drops the score below 50 and turns both score and max stretch to error */
	for (int32_t tick = 16 * EA_TICKS_PER_MINUTE + 1; tick <= 80 * EA_TICKS_PER_MINUTE; ++tick)
	{
		timer_at(a, (uint64_t)tick * EA_PERIOD_MS, typing, false);
	}
	ea_views_sync();
	DD_EXPECT(t, ea_daily_today(&a->dashboard.daily)->score < 50);
	if (score != NULL && stretch != NULL)
	{
		DD_EXPECT_EQ_U64(t, theme.error, score->color);
		DD_EXPECT_EQ_U64(t, theme.error, stretch->color);
	}
	done(a);
}

static const dd_test_case cases[] = {
	{"layout", test_layout},
	{"window_actions", test_window_actions},
	{"delay_editor", test_delay_editor},
	{"event_and_reminder_policy", test_event_and_reminder_policy},
	{"ui_render_and_edit_model", test_ui_render_and_edit_model},
	{"label_colors", test_label_colors},
	{"sampling_flush_and_session_events", test_sampling_flush_and_session_events},
	{"frame_teardown_flushes", test_frame_teardown_flushes},
	{"a_recovered_failure_is_logged_again", test_a_recovered_failure_is_logged_again},
	{"a_torn_save_does_not_count_a_break_twice", test_a_torn_save_does_not_count_a_break_twice},
	{"coalesced_periods_count_toward_a_save", test_coalesced_periods_count_toward_a_save},
	{"midnight_rolls_today_without_known_input", test_midnight_rolls_today_without_known_input},
	{"a_new_interval_rescores_today", test_a_new_interval_rescores_today},
	{"an_eye_reminder_is_not_skipped", test_an_eye_reminder_is_not_skipped},
	{"unknown_activity", test_unknown_activity},
	{"without_a_tray", test_without_a_tray},
	{"shared_controls_and_policy_state", test_shared_controls_and_policy_state},
	{"edit_without_scratch", test_edit_without_scratch},
	{"data_folder", test_data_folder},
	{"data_folder_argument", test_data_folder_argument},
};

const dd_test_suite ea_dashboard_suite = {"dashboard", cases, sizeof cases / sizeof cases[0]};
