#include "dashboard.h"

#include "libdesktop/base.h"
#include "libdesktop/text/json_write.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* What the activity graph and the day's figures say when the input is not reported. */
static const char activity_unknown_notice[] = "This desktop does not report keyboard and mouse activity";

/* The tips a break reminder rotates through: the posture and the eyes, in turn. */
static const char* const posture_tips[] = {
	"Roll your shoulders back and down",
	"Stretch your wrists - extend and flex",
	"Adjust your chair so feet are flat on the floor",
	"Blink deliberately - your eyes need moisture",
	"Stand up and stretch your legs",
	"Look away from the screen at something distant",
	"Relax your jaw and unclench your teeth",
	"Check your posture - sit up straight",
};

enum
{
	EA_POSTURE_TIPS = (int)(sizeof posture_tips / sizeof posture_tips[0])
};

static void add_text(ld_string_buf* text, const char* s)
{
	ld_string_buf_add(text, dd_string_cstr(s));
}

static double tenths(const int64_t ticks)
{
	return round((double)ticks * 10.0 / EA_TICKS_PER_MINUTE) / 10.0;
}

static dd_string date_of(const ea_daily_record* record)
{
	return dd_string_cstr(record->date);
}

/* Logs a store's failure once: the same failure is not logged again until that store has saved, so its next failure is
   reported. */
static void report(ea_dashboard* d, const ea_report slot, const char* what, const char* diagnostic)
{
	char message[EA_NOTICE_BYTES];
	(void)snprintf(message, sizeof message, "ergo-active %s persistence failed: %s", what, diagnostic);
	if (strcmp(message, d->reported[slot]) == 0)
	{
		return;
	}
	(void)snprintf(d->reported[slot], sizeof d->reported[slot], "%s", message);
	d->host->log(d->host->ctx, dd_string_cstr(message));
}

static void set_notice(ea_dashboard* d, const char* text)
{
	(void)snprintf(d->notice, sizeof d->notice, "%s", text);
}

static void show_break_reminder(ea_dashboard* d, const int32_t last_break)
{
	char message[EA_BALLOON_TIP_BYTES];
	(void)snprintf(message, sizeof message, "You have not had a 3 minute break for %" PRId32 " or more minutes!",
	               last_break);
	const char* const posture = posture_tips[d->posture_tip_index % EA_POSTURE_TIPS];
	d->posture_tip_index = (d->posture_tip_index + 1) % EA_POSTURE_TIPS;

	ea_balloon* balloon = &d->balloon;
	balloon->pending = true;
	(void)snprintf(balloon->title, sizeof balloon->title, "ergo-active - Take a Break!");
	(void)snprintf(balloon->text, sizeof balloon->text, "%s\n%s", message, posture);
	(void)snprintf(balloon->tooltip, sizeof balloon->tooltip, "%s", message);
	if (!d->tray_installed)
	{
		char notice[EA_NOTICE_BYTES];
		(void)snprintf(notice, sizeof notice, "Take a break! %s.", posture);
		set_notice(d, notice);
	}
	d->last_balloon_ticks = 0;
}

static void show_eye_reminder(ea_dashboard* d)
{
	static const char eye_line[] = "Look at something 20 feet away for 20 seconds.";
	ea_balloon* balloon = &d->balloon;
	balloon->pending = true;
	(void)snprintf(balloon->title, sizeof balloon->title, "ergo-active - 20-20-20 Rule");
	(void)snprintf(balloon->text, sizeof balloon->text, "%s\nYour eyes will thank you!", eye_line);
	(void)snprintf(balloon->tooltip, sizeof balloon->tooltip, "Eye break reminder");
	if (!d->tray_installed)
	{
		set_notice(d, eye_line);
	}
	d->last_balloon_ticks = 0;
	ea_usage_eye_reminder_shown(&d->usage);
}

/* The status line, and the urgency, from the stretch, the interval and today's score as they are now. */
static void refresh_status(ea_dashboard* d)
{
	const int32_t delay = d->delay.value;
	const int32_t last_break = ea_usage_last_break_minutes(&d->usage);
	d->urgency = ea_urgency_level(last_break, delay);
	const int32_t overdue = last_break - delay;
	const int32_t score = ea_daily_today(&d->daily)->score;
	if (!d->activity_known)
	{
		(void)snprintf(d->status, sizeof d->status, "ergo-active");
	}
	else if (overdue > 0)
	{
		(void)snprintf(d->status, sizeof d->status, "ergo-active - Break overdue by %" PRId32 "m | Score: %" PRId32,
		               overdue, score);
	}
	else
	{
		(void)snprintf(d->status, sizeof d->status, "ergo-active - Next break in %" PRId32 "m | Score: %" PRId32,
		               -overdue, score);
	}
}

/* The break interval may have changed: today's score is measured against the one now set, and a status line already
   shown says so. */
static void interval_changed(ea_dashboard* d)
{
	if (d->daily.break_interval != d->delay.value)
	{
		ea_daily_set_break_interval(&d->daily, d->delay.value);
		if (d->status[0] != '\0')
		{
			refresh_status(d);
		}
	}
}

void ea_dashboard_open(ea_dashboard* d, const ea_host* host, const bool stored, dd_arena* scratch)
{
	memset(d, 0, sizeof *d);
	d->host = host;
	d->scratch = scratch;
	d->activity_known = true;

	ea_usage_open(&d->usage, host, stored, scratch);
	ea_daily_open(&d->daily, host, stored, scratch);
	const int32_t saved = host->load_delay(host->ctx, EA_MIN_DELAY, EA_MAX_DELAY, EA_DEFAULT_DELAY);
	ea_delay_init(&d->delay, EA_MIN_DELAY, EA_MAX_DELAY, saved);
	d->delay_saved = d->delay.value;
	ea_daily_set_break_interval(&d->daily, d->delay.value);

	if (d->usage.error[0] != '\0')
	{
		report(d, EA_REPORT_USAGE, "usage", d->usage.error);
	}
	if (d->daily.error[0] != '\0')
	{
		report(d, EA_REPORT_HISTORY, "history", d->daily.error);
	}
	/* Damage is not an error the stores report: what was not loaded is logged once, here. */
	if (d->usage.damaged)
	{
		host->log(host->ctx,
		          dd_string_cstr("ergo-active usage.dat is damaged or from another version: its window starts "
		                         "empty"));
	}
	if (d->daily.skipped > 0)
	{
		char line[EA_NOTICE_BYTES];
		(void)snprintf(line, sizeof line, "ergo-active history.csv: %" PRId32 " damaged or repeated row(s) not loaded",
		               d->daily.skipped);
		host->log(host->ctx, dd_string_cstr(line));
	}
}

void ea_dashboard_attach(ea_dashboard* d, const uint64_t now_ms)
{
	int64_t completed = 0;
	d->last_timer_ms = now_ms;
	if (ea_usage_take_break_while_closed(&d->usage, &completed))
	{
		ea_daily_record_break_at(&d->daily, completed);
	}
}

void ea_dashboard_set_tray(ea_dashboard* d, const bool installed)
{
	d->tray_installed = installed;
}

uint64_t ea_dashboard_take_periods(ea_dashboard* d, const uint64_t now_ms)
{
	const uint64_t elapsed = now_ms >= d->last_timer_ms ? now_ms - d->last_timer_ms : 0;
	const uint64_t periods = elapsed / EA_PERIOD_MS;
	if (periods > 0)
	{
		d->last_timer_ms += periods * EA_PERIOD_MS;
	}
	return periods;
}

void ea_dashboard_apply(ea_dashboard* d, const uint64_t periods, const ea_input_sample input, const bool locked)
{
	/* The periods before this one were missed. This sample reports the input since the last one, so a known sample says
	   those periods were idle, and a break they complete counts once, on the local day it completed in. An unknown sample
	   says nothing of them: they are neither use nor rest, and no break can come of them. */
	if (periods >= 2 && input.known)
	{
		const ea_step_events gap = ea_usage_age(&d->usage, (int64_t)(periods - 1));
		if (gap.break_completed)
		{
			/* The last missed period ends a tick before now, so the break ended ticks_after_break + 1 ticks before now. */
			const int64_t now = d->host->utc_now(d->host->ctx);
			ea_daily_record_break_at(&d->daily, now - (gap.ticks_after_break + 1) * EA_UNITS_PER_TICK);
			d->notice[0] = '\0';
		}
	}
	/* Today starts at midnight whether or not the input is known to record anything in it. */
	ea_daily_roll(&d->daily);

	/* Activity the system does not report is neither use nor rest: nothing is recorded and no reminder is due. */
	d->activity_known = input.known;
	if (input.known)
	{
		const ea_step_events events = ea_usage_step(&d->usage, locked ? 0 : input.mouse, locked ? 0 : input.keyboard);
		/* The throttle measures the time since the last reminder, so the periods a coalesced callback covers count
		   as much as this one. Its count stops at INT32_MAX. */
		const uint64_t room = (uint64_t)(INT32_MAX - d->last_balloon_ticks);
		d->last_balloon_ticks += (int32_t)(periods < room ? periods : room);
		const ea_tick_sample sample = {
			.keyboard = !locked && input.keyboard > 0,
			.mouse = !locked && input.mouse > 0,
			.locked = locked,
			.stretch_minutes = ea_usage_last_break_minutes(&d->usage),
			.break_interval = d->delay.value,
		};
		ea_daily_record_tick(&d->daily, &sample);
		if (events.break_completed)
		{
			ea_daily_record_break(&d->daily);
			d->notice[0] = '\0';
		}
		if (events.micro_pause)
		{
			ea_daily_record_micro_pause(&d->daily);
		}
	}

	const int32_t delay = d->delay.value;
	const int32_t last_break = ea_usage_last_break_minutes(&d->usage);
	if (input.known && d->last_balloon_ticks / EA_TICKS_PER_MINUTE > 3 && ea_usage_is_active(&d->usage))
	{
		switch (ea_choose_reminder(true, last_break, delay, ea_usage_should_show_eye_reminder(&d->usage)))
		{
		case EA_REMINDER_BREAK_WARNING: show_break_reminder(d, last_break); break;
		case EA_REMINDER_EYE_STRAIN: show_eye_reminder(d); break;
		case EA_REMINDER_NONE: break;
		}
	}

	refresh_status(d);

	/* Every period the call covers is one the files have not saved, a coalesced gap's as much as this one. */
	const uint64_t unsaved = (uint64_t)d->ticks_since_flush + periods;
	if (unsaved >= EA_FLUSH_TICKS)
	{
		d->ticks_since_flush = 0;
		d->save_due = true;
	}
	else
	{
		d->ticks_since_flush = (int32_t)unsaved;
	}
}

bool ea_dashboard_save_due(const ea_dashboard* d)
{
	return d->save_due;
}

/* A save's failures, as they are applied on the loop's thread: a failure is logged once until its store saves again, and
   usage.dat is only reported where it was attempted, after history.csv saved. */
static void apply_outcome(ea_dashboard* d, const ea_outcome* outcome)
{
	if (outcome->history_status == DD_OK)
	{
		d->daily.error[0] = '\0';
		d->reported[EA_REPORT_HISTORY][0] = '\0';
	}
	else
	{
		(void)snprintf(d->daily.error, sizeof d->daily.error, "%s", outcome->history_error);
		report(d, EA_REPORT_HISTORY, "history", d->daily.error);
	}
	if (!outcome->usage_attempted)
	{
		return;
	}
	if (outcome->usage_status == DD_OK)
	{
		d->usage.error[0] = '\0';
		d->reported[EA_REPORT_USAGE][0] = '\0';
	}
	else
	{
		(void)snprintf(d->usage.error, sizeof d->usage.error, "%s", outcome->usage_error);
		report(d, EA_REPORT_USAGE, "usage", d->usage.error);
	}
}

/* The files as they stand, formatted into the slices a save publishes. */
static void format_files(const ea_dashboard* d, const dd_slice_u8 history, const dd_slice_u8 usage, ea_files* files)
{
	files->history = dd_view_u8_make(history.p, ea_daily_format(&d->daily, history));
	files->usage = dd_view_u8_make(usage.p, ea_usage_format(&d->usage, usage));
	files->history_stored = d->daily.stored;
	files->usage_stored = d->usage.stored;
}

void ea_dashboard_snapshot(ea_dashboard* d, const dd_slice_u8 history, const dd_slice_u8 usage, ea_files* files,
                           uint64_t* sequence)
{
	d->save_due = false;
	d->save_sequence += 1;
	*sequence = d->save_sequence;
	format_files(d, history, usage, files);
}

void ea_dashboard_saved(ea_dashboard* d, const ea_outcome* outcome)
{
	/* A save made since this one reports its own outcome, so an older one is dropped rather than applied after it. */
	if (outcome->sequence == d->save_sequence)
	{
		apply_outcome(d, outcome);
	}
}

static void save_delay(ea_dashboard* d)
{
	dd_error error = {0};
	if (d->host->save_delay(d->host->ctx, d->delay.value, &error) == DD_OK)
	{
		d->delay_saved = d->delay.value;
		d->reported[EA_REPORT_SETTINGS][0] = '\0';
	}
	else
	{
		report(d, EA_REPORT_SETTINGS, "settings", error.text);
	}
}

void ea_dashboard_save_delay_if_changed(ea_dashboard* d)
{
	if (d->delay.value != d->delay_saved)
	{
		save_delay(d);
	}
}

/* history.csv first, then usage.dat only once it has saved: usage.dat says what the days have counted, so a save that
   stops between the two is found when usage.dat is read, and the days neither lose nor count again what lies between. This
   save is made on the loop's thread, and only where the writer is stopped or cannot be started, so it never interleaves
   with one of the writer's. */
void ea_dashboard_flush(ea_dashboard* d)
{
	d->save_due = false;
	d->save_sequence += 1;
	const dd_arena_mark mark = dd_arena_save(d->scratch);
	const dd_slice_u8 history = dd_arena_bytes(d->scratch, EA_HISTORY_MAX_BYTES);
	const dd_slice_u8 usage = dd_arena_bytes(d->scratch, EA_USAGE_FILE_BYTES);
	ea_outcome outcome;
	if (history.p == NULL || usage.p == NULL)
	{
		memset(&outcome, 0, sizeof outcome);
		outcome.history_status = DD_NO_MEMORY;
		(void)snprintf(outcome.history_error, sizeof outcome.history_error, "could not format history.csv");
		apply_outcome(d, &outcome);
	}
	else
	{
		ea_files files;
		format_files(d, history, usage, &files);
		ea_publish(d->host, &files, d->save_sequence, &outcome);
		apply_outcome(d, &outcome);
	}
	dd_arena_restore(d->scratch, mark);
	save_delay(d);
}

void ea_dashboard_close(ea_dashboard* d)
{
	ea_dashboard_flush(d);
}

ea_close ea_close_decision(const bool session_ending, const bool tray_installed)
{
	return session_ending || !tray_installed ? EA_CLOSE_NOW : EA_CLOSE_ASK;
}

/* Digits are the only text the box keeps: a pasted space or letter is dropped as it is typed. The digits kept are as many
   as the delay's text holds. */
bool ea_dashboard_edit_changed(ea_dashboard* d, const dd_string typed)
{
	uint8_t digits[sizeof d->delay.text - 1];
	size_t count = 0;
	bool digits_only = true;
	for (size_t i = 0; i < typed.len; ++i)
	{
		if (typed.p[i] < '0' || typed.p[i] > '9')
		{
			digits_only = false;
		}
		else if (count < sizeof digits)
		{
			digits[count++] = typed.p[i];
		}
	}
	if (digits_only)
	{
		ea_delay_text_changed(&d->delay, typed);
		interval_changed(d);
		return false;
	}

	ea_delay_text_changed(&d->delay, dd_string_make(digits, count));
	d->delay.version += 1;
	interval_changed(d);
	return true;
}

void ea_dashboard_edit_committed(ea_dashboard* d)
{
	ea_delay_commit(&d->delay);
	interval_changed(d);
}

void ea_dashboard_slider_moved(ea_dashboard* d, const int32_t value)
{
	ea_delay_set_value(&d->delay, value);
	interval_changed(d);
}

int32_t ea_dashboard_set_break_interval(ea_dashboard* d, const int32_t minutes)
{
	ea_delay_set_value(&d->delay, minutes);
	interval_changed(d);
	return d->delay.value;
}

/* ---- What the agent reads --------------------------------------------------------------------------------------------- */

void ea_dashboard_agent_view(const ea_dashboard* d, txt_json_writer* json, ld_string_buf* text)
{
	const ea_daily_record* today = ea_daily_today(&d->daily);
	const int32_t interval = d->delay.value;
	const int32_t next_break = ea_usage_minutes_until_warning(&d->usage, interval);
	txt_json_writer_member_integer(json, dd_string_cstr("break_interval_minutes"), interval);
	txt_json_writer_member_boolean(json, dd_string_cstr("activity_known"), d->activity_known);
	if (d->notice[0] != '\0')
	{
		txt_json_writer_member_text(json, dd_string_cstr("notice"), dd_string_cstr(d->notice));
	}
	txt_json_writer_key(json, dd_string_cstr("status"));
	txt_json_writer_object(json);
	txt_json_writer_member_integer(json, dd_string_cstr("score"), today->score);
	txt_json_writer_member_integer(json, dd_string_cstr("active_minutes"), today->active_minutes);
	txt_json_writer_member_integer(json, dd_string_cstr("next_break_minutes"), next_break);
	txt_json_writer_member_integer(json, dd_string_cstr("breaks"), today->break_count);
	txt_json_writer_member_integer(json, dd_string_cstr("longest_stretch_minutes"), today->longest_stretch);
	txt_json_writer_member_integer(json, dd_string_cstr("micro_pauses"), today->micro_pauses);
	txt_json_writer_end_object(json);

	char line[EA_NOTICE_BYTES + 512];
	(void)snprintf(line, sizeof line,
	               "Score %" PRId32 ": active %" PRId32 "h %" PRId32 "m today, next break in %" PRId32 "m, %" PRId32
	               " breaks, longest stretch %" PRId32 "m, %" PRId32 " micro-pauses. Break interval %" PRId32
	               " minutes.",
	               today->score, today->active_minutes / 60, today->active_minutes % 60, next_break, today->break_count,
	               today->longest_stretch, today->micro_pauses, interval);
	ld_string_buf_add(text, dd_string_cstr(line));
	if (!d->activity_known)
	{
		add_text(text, "\n");
		add_text(text, activity_unknown_notice);
		add_text(text, ".");
	}
	if (d->notice[0] != '\0')
	{
		add_text(text, "\n");
		add_text(text, d->notice);
	}
}

void ea_dashboard_agent_summary(const ea_dashboard* d, const int32_t bucket_minutes, txt_json_writer* json,
                                ld_string_buf* text)
{
	const ea_daily_record* today = ea_daily_today(&d->daily);
	const int32_t interval = d->delay.value;
	const int32_t since_break = ea_usage_last_break_minutes(&d->usage);
	const int32_t next_break = ea_usage_minutes_until_warning(&d->usage, interval);
	const int32_t urgency = ea_usage_urgency(&d->usage, interval);
	const char* const urgency_name = urgency == 2 ? "overdue" : urgency == 1 ? "approaching" : "ok";

	const int32_t bucket = bucket_minutes < 5 ? 5 : bucket_minutes > 60 ? 60 : bucket_minutes;
	const int32_t ticks_per_bucket = bucket * EA_TICKS_PER_MINUTE;
	const ea_tick* uses = d->usage.uses;
	const uint8_t* breaks = d->usage.break_markers;

	txt_json_writer_member_text(json, dd_string_cstr("date"), date_of(today));
	txt_json_writer_member_integer(json, dd_string_cstr("score"), today->score);
	txt_json_writer_member_integer(json, dd_string_cstr("active_minutes"), today->active_minutes);
	txt_json_writer_member_integer(json, dd_string_cstr("minutes_since_break"), since_break);
	txt_json_writer_member_integer(json, dd_string_cstr("next_break_minutes"), next_break);
	txt_json_writer_member_text(json, dd_string_cstr("urgency"), dd_string_cstr(urgency_name));
	txt_json_writer_member_integer(json, dd_string_cstr("break_interval_minutes"), interval);
	txt_json_writer_member_integer(json, dd_string_cstr("breaks"), today->break_count);
	txt_json_writer_member_integer(json, dd_string_cstr("longest_stretch_minutes"), today->longest_stretch);
	txt_json_writer_member_integer(json, dd_string_cstr("micro_pauses"), today->micro_pauses);
	txt_json_writer_member_number(json, dd_string_cstr("keyboard_minutes"), tenths(today->keyboard_ticks));
	txt_json_writer_member_number(json, dd_string_cstr("mouse_minutes"), tenths(today->mouse_ticks));
	txt_json_writer_member_number(json, dd_string_cstr("idle_minutes"), tenths(today->idle_ticks));
	txt_json_writer_member_number(json, dd_string_cstr("locked_minutes"), tenths(today->locked_ticks));
	txt_json_writer_member_boolean(json, dd_string_cstr("activity_known"), d->activity_known);
	txt_json_writer_member_integer(json, dd_string_cstr("bucket_minutes"), bucket);
	txt_json_writer_key(json, dd_string_cstr("timeline"));
	txt_json_writer_array(json);

	/* Oldest to newest buckets covering the four-hour rolling window. */
	for (int32_t end_tick = EA_WINDOW_TICKS; end_tick > 0; end_tick -= ticks_per_bucket)
	{
		const int32_t start_tick = end_tick - ticks_per_bucket > 0 ? end_tick - ticks_per_bucket : 0;
		int32_t keyboard = 0;
		int32_t mouse = 0;
		int32_t breaking = 0;
		for (int32_t t = start_tick; t < end_tick; ++t)
		{
			if (uses[t].keyboard > 0)
			{
				++keyboard;
			}
			if (uses[t].mouse > 0)
			{
				++mouse;
			}
			if (breaks[t] != 0)
			{
				++breaking;
			}
		}
		txt_json_writer_object(json);
		txt_json_writer_member_integer(json, dd_string_cstr("minutes_ago"), end_tick / EA_TICKS_PER_MINUTE);
		txt_json_writer_member_integer(json, dd_string_cstr("keyboard_ticks"), keyboard);
		txt_json_writer_member_integer(json, dd_string_cstr("mouse_ticks"), mouse);
		txt_json_writer_member_integer(json, dd_string_cstr("break_ticks"), breaking);
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);

	char line[512];
	(void)snprintf(line, sizeof line,
	               "%s: score %" PRId32 ", active %" PRId32 "m, next break in %" PRId32 "m (%s), %" PRId32
	               " breaks, max stretch %" PRId32 "m, %" PRId32 " micro-pauses, interval %" PRId32 "m.",
	               today->date, today->score, today->active_minutes, next_break, urgency_name, today->break_count,
	               today->longest_stretch, today->micro_pauses, interval);
	ld_string_buf_add(text, dd_string_cstr(line));
}

void ea_dashboard_agent_history(const ea_dashboard* d, const int32_t max_days, txt_json_writer* json,
                                ld_string_buf* text)
{
	const size_t total = d->daily.count;
	const int32_t wanted = max_days < 1 ? 1 : max_days > EA_MAX_HISTORY ? EA_MAX_HISTORY : max_days;
	const size_t count = total < (size_t)wanted ? total : (size_t)wanted;
	const size_t first = total - count;

	int64_t sum_score = 0;
	int64_t sum_active = 0;
	int64_t sum_breaks = 0;
	txt_json_writer_member_integer(json, dd_string_cstr("days"), (int64_t)count);
	txt_json_writer_key(json, dd_string_cstr("records"));
	txt_json_writer_array(json);

	char line[EA_NOTICE_BYTES];
	(void)snprintf(line, sizeof line, "%zu day%s of activity history:", count, count == 1 ? "" : "s");
	ld_string_buf_add(text, dd_string_cstr(line));
	for (size_t i = first; i < total; ++i)
	{
		const ea_daily_record* r = &d->daily.records[i];
		sum_score += r->score;
		sum_active += r->active_minutes;
		sum_breaks += r->break_count;
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, dd_string_cstr("date"), date_of(r));
		txt_json_writer_member_integer(json, dd_string_cstr("score"), r->score);
		txt_json_writer_member_integer(json, dd_string_cstr("active_minutes"), r->active_minutes);
		txt_json_writer_member_integer(json, dd_string_cstr("breaks"), r->break_count);
		txt_json_writer_member_integer(json, dd_string_cstr("longest_stretch_minutes"), r->longest_stretch);
		txt_json_writer_member_integer(json, dd_string_cstr("micro_pauses"), r->micro_pauses);
		txt_json_writer_member_number(json, dd_string_cstr("keyboard_minutes"), tenths(r->keyboard_ticks));
		txt_json_writer_member_number(json, dd_string_cstr("mouse_minutes"), tenths(r->mouse_ticks));
		txt_json_writer_member_number(json, dd_string_cstr("idle_minutes"), tenths(r->idle_ticks));
		txt_json_writer_member_number(json, dd_string_cstr("locked_minutes"), tenths(r->locked_ticks));
		txt_json_writer_end_object(json);

		(void)snprintf(line, sizeof line,
		               "\n  %s: score %" PRId32 ", active %" PRId32 "m, %" PRId32 " breaks, max stretch %" PRId32 "m",
		               r->date, r->score, r->active_minutes, r->break_count, r->longest_stretch);
		ld_string_buf_add(text, dd_string_cstr(line));
	}
	txt_json_writer_end_array(json);

	const double average_score = count > 0 ? (double)sum_score / (double)count : 0.0;
	const double average_active = count > 0 ? (double)sum_active / (double)count : 0.0;
	txt_json_writer_member_number(json, dd_string_cstr("average_score"), round(average_score * 10.0) / 10.0);
	txt_json_writer_member_number(json, dd_string_cstr("average_active_minutes"), round(average_active * 10.0) / 10.0);
	txt_json_writer_member_integer(json, dd_string_cstr("total_breaks"), sum_breaks);
}
